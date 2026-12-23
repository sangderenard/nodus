// link_hub: the top canvas's end of a link's hub. Two linked instances coordinate over the link's control pair, from one
// top canvas to the other and back. The row stands above the link's control sender: the peer's hub packets come in on its
// port "arrivals" (from nodus.link.hub.sort, in the control receive table) and its own go on the stack, to be sent.
//
// What it is for (owner, 2026-12-23: "any links to also involve a top canvas to top canvas bidirectional hub so that
// authentication can occur over it and meta data has a place to flow"): cables between the two instances are links of
// their own (nodus_headless_cross_cable), and this is where they are introduced. The instance that hosts a cable offers it
// (offer_link); the other asks for it by name; the answer is where to dial and a ticket, or a rendezvous key, that opens
// that one connection and soon expires. The cable's own key never leaves the instance that holds it. A cable that closes
// is asked for again. Both sides also tell each other how each such cable stands: held bytes, pauses, tensors.
#include "nodus_link_rows.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace nodus::link {

class LinkHubRow final : public ITool {
public:
    LinkHubRow(std::string row_id, std::string link_id) : row_id_(std::move(row_id)), link_id_(std::move(link_id)) {}
    LinkHubRow() : row_id_("nodus.link.hub") {}
    ~LinkHubRow() override { drop(); }
    const char* id_cstr() const noexcept override { return row_id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Link hub"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { drop(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "arrivals", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (link_id_.empty() || !ctx.stack.raw || !ctx.row_ports || !ctx.row_ports->consume) return;
        ControlPacket p;
        while (take(*ctx.row_ports, p)) answer(p);
        const auto now = std::chrono::steady_clock::now();
        EndpointReport hub;
        if (now >= next_ && link_endpoint_report(link_id_, &hub)) {
            next_ = now + std::chrono::milliseconds(100);
            if (hub.state != EndpointState::Linked) {   // what waited was for a peer that has gone
                drop();
                told_.clear();
                meeting_.clear();
            } else {
                for (const auto& name : links_wanted(link_id_)) say(Op::Want, name, {});
                if (now >= tell_) { tell_ = now + std::chrono::seconds(2); tell_states(); }
            }
        }
        // The sender takes one packet a run. One already waiting on the stack goes first, every other time.
        ValueTypeId top = kInvalidValueTypeId;
        nodus::tensors::AbstractTensorHandle there{};
        const bool waits = raw_stack_peek_type(*ctx.stack.raw, top) && top == ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR) &&
                           raw_stack_peek_abstract_tensor(*ctx.stack.raw, there) && there.id;
        if (!out_.empty() && (!waits || yielded_) && raw_stack_push_abstract_tensor(*ctx.stack.raw, {out_.front()})) {
            out_.pop_front();
            yielded_ = false;
        } else yielded_ = waits;
        if (ctx.row_ports->holds) ctx.row_ports->holds(ctx.row_ports->host, int32_t(out_.size()));
    }

private:
    // One packet: op u8 | name length u8 | name | the op's bytes. Names are 1..60 bytes.
    //   Want, Refuse: nothing.
    //   Meet: kind u8 (0 ws, 1 wss, 2 udp) | port u16 | expires u64 | link id [16] | host length u8 | host | prefix length u8 | prefix
    //   Pass: which u8 (0 control ticket, 1 bulk ticket, 2 rendezvous key, 3 seal key) | its bytes. A Meet's follow it, in this order.
    //   State: EndpointState u8 | the eight counts of LinkPeerState, u64 each
    enum class Op : uint8_t { Want = 1, Refuse = 2, Meet = 3, Pass = 4, State = 5 };
    static constexpr size_t kMostWaiting = 256;

    void drop() {
        for (const auto t : out_) nodus_tensor_destroy(t);
        out_.clear();
    }
    static bool take(const ToolRowPortAccess& ports, ControlPacket& p) {   // false: nothing more has arrived
        for (;;) {
            uint64_t t = 0;
            size_t got = 0;
            if (!ports.consume(ports.host, 0, &t, sizeof(t), &got) || got != sizeof(t) || !t) return false;
            uint8_t b[kControlPacketBytes];
            const bool read = nodus_tensor_read(t, 0, b, sizeof(b)) == int64_t(sizeof(b)) && decode_control(b, sizeof(b), p) &&
                              p.kind == uint16_t(ControlKind::Hub);
            nodus_tensor_destroy(t);
            if (read) return true;
        }
    }
    void say(Op op, const std::string& name, const std::vector<uint8_t>& body) {
        ControlPacket p;
        p.kind = uint16_t(ControlKind::Hub); p.seq = ++seq_; p.length = uint32_t(2 + name.size() + body.size());
        if (name.empty() || name.size() > 60 || p.length > kControlPayloadBytes || out_.size() >= kMostWaiting) return;
        p.payload[0] = uint8_t(op); p.payload[1] = uint8_t(name.size());
        std::memcpy(p.payload.data() + 2, name.data(), name.size());
        if (!body.empty()) std::memcpy(p.payload.data() + 2 + name.size(), body.data(), body.size());
        uint8_t b[kControlPacketBytes];
        encode_control(p, b);
        const uint64_t shape[1] = {sizeof(b)};
        const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (t && nodus_tensor_write(t, 0, b, sizeof(b)) == int64_t(sizeof(b))) out_.push_back(t);
        else if (t) nodus_tensor_destroy(t);
    }
    void answer(const ControlPacket& p) {
        if (p.length < 3) return;
        const auto op = Op(p.payload[0]);
        const size_t named = p.payload[1], at = 2 + named;
        if (!named || named > 60 || at > p.length) return;
        const std::string name(reinterpret_cast<const char*>(p.payload.data()) + 2, named);
        const std::vector<uint8_t> body(p.payload.begin() + ptrdiff_t(at), p.payload.begin() + ptrdiff_t(p.length));
        if (op == Op::Want) return give(name);
        if (op == Op::Refuse) { meeting_.erase(name); return link_refused(link_id_, name); }
        if (op == Op::State) {
            if (body.size() != 65 || body[0] > 3) return;
            LinkPeerState s;
            s.state = EndpointState(body[0]);
            for (size_t i = 0; i < s.counts.size(); ++i) s.counts[i] = get_le(body.data() + 1 + 8 * i, 8);
            return set_link_peer_state(link_id_, name, s);
        }
        if (op == Op::Meet) {
            LinkIntroduction to;
            size_t k = 27;
            const auto text = [&](std::string& s) {
                if (k >= body.size() || !body[k] || body.size() - k - 1 < body[k]) return false;
                s.assign(reinterpret_cast<const char*>(body.data()) + k + 1, body[k]);
                k += size_t(1) + body[k];
                return true;
            };
            if (body.size() < 31 || body[0] > 2 || meeting_.size() >= 256) return;
            to.kind = body[0]; to.port = uint16_t(get_le(body.data() + 1, 2)); to.expires_at = get_le(body.data() + 3, 8);
            std::memcpy(to.link_id.data(), body.data() + 11, 16);
            if (!text(to.host) || !text(to.prefix) || k != body.size() || !to.port) return;
            meeting_[name] = to;
            return;
        }
        const auto to = meeting_.find(name);
        if (op != Op::Pass || to == meeting_.end() || body.empty()) return;
        const bool udp = to->second.kind == 2;
        if (body[0] == 2 && udp && body.size() == 33) std::memcpy(to->second.key.data(), body.data() + 1, 32);
        else if (body[0] == 3 && !udp && body.size() == 33) {
            std::memcpy(to->second.key.data(), body.data() + 1, 32);
            to->second.sealed = true;
            return;   // the tickets are still to come
        } else if (body[0] < 2 && !udp && body.size() == 1 + kTicketBytes) {
            std::memcpy((body[0] ? to->second.bulk : to->second.control).data(), body.data() + 1, kTicketBytes);
            if (!body[0]) return;   // the bulk ticket is still to come
        } else return;
        introduce_link(link_id_, name, to->second);
        meeting_.erase(to);
    }
    void give(const std::string& name) {
        LinkIntroduction to;
        if (!link_introduction(link_id_, name, &to)) return say(Op::Refuse, name, {});
        std::vector<uint8_t> b(27);
        b[0] = to.kind; put_le(b.data() + 1, to.port, 2); put_le(b.data() + 3, to.expires_at, 8);
        std::memcpy(b.data() + 11, to.link_id.data(), 16);
        for (const auto* s : {&to.host, &to.prefix}) { b.push_back(uint8_t(s->size())); b.insert(b.end(), s->begin(), s->end()); }
        say(Op::Meet, name, b);
        const auto pass = [&](uint8_t which, const uint8_t* p, size_t n) {
            std::vector<uint8_t> v{which};
            v.insert(v.end(), p, p + n);
            say(Op::Pass, name, v);
        };
        if (to.kind == 2) return pass(2, to.key.data(), to.key.size());
        if (to.sealed) pass(3, to.key.data(), to.key.size());
        pass(0, to.control.data(), to.control.size());
        pass(1, to.bulk.data(), to.bulk.size());
    }
    void tell_states() {
        for (const auto& [name, s] : hub_links(link_id_)) {
            std::vector<uint8_t> b(65);
            b[0] = uint8_t(s.state);
            for (size_t i = 0; i < s.counts.size(); ++i) put_le(b.data() + 1 + 8 * i, s.counts[i], 8);
            auto& last = told_[name];
            if (last == b) continue;
            last = b;
            say(Op::State, name, b);
        }
    }
    std::string row_id_, link_id_;
    std::deque<uint64_t> out_;
    std::map<std::string, LinkIntroduction> meeting_;       // introductions whose tickets are still arriving
    std::map<std::string, std::vector<uint8_t>> told_;
    std::chrono::steady_clock::time_point next_{}, tell_{};
    uint32_t seq_ = 0;
    bool yielded_ = false;
};

}  // namespace nodus::link

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::link::LinkHubRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
