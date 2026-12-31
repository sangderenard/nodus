#pragma once
// The Nodus link on a canvas: four rows, one per FIFO, sharing one link endpoint. Each row has one duty (owner,
// 2026-11-21: "rows should not be doing double duty, if you want double duty bake a plugin from a table with two rows").
//   <id>.control.send     pops a U8 [256] tensor (one ControlPacket) off the stack and sends it
//   <id>.control.receive  pushes each arrived ControlPacket onto the stack, a U8 [256] tensor
//   <id>.bulk.send        pops any dense tensor off the stack and sends it
//   <id>.bulk.receive     pushes each arrived tensor onto the stack, with the sender's dtype and shape
// A receive row pushes one arrival at a time, once the last has left its stack; put it in a stack-loopback table.
// Arrivals go onto the stack (owner, 2026-11-21: "at no point did I ever say arrival should be redirected by a port
// instead of being fed into the stack"); the table's Output rows carry them on. Put sending and receiving rows in
// separate tables, so a refused send waiting on a stack is never mistaken for an arrival.
// The endpoint is a host (a LinkListener on 127.0.0.1, one peer at a time) or a dialer (a LinkDialer, one dial: tickets
// are single use). Every row polls it; nothing blocks. A sent input is copied when accepted and stays the caller's; an
// arrival belongs to whoever pops it. A refused input is restored to the stack with succeeded=false and the rows below
// it run. An arrival waits in the endpoint while the last one is still on the stack.
// Research case 98d49cb8520e44d092c5d134c37c3c32, stage 2. Include before <windows.h> (winsock).
#include "nodus_link.h"
#include "nodus_link_wss.h"
#include "nodus_link_udp.h"
#include "nodus_link_seal.h"
#include "tool_registry.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nodus::link {

// <family>-<32 lowercase hex>-<decimal ordinal, no leading zero>: the name of a link the service arms with
// short-lived tickets. The service derives the digest and the ordinal from its own receipts.
inline bool leased_link_name(const std::string& name, const std::string& family) {
    const size_t at = family.size() + 1, dash = at + 32;
    if (!name.starts_with(family + "-") || name.size() < dash + 2 || name.size() > dash + 11 || name[dash] != '-') return false;
    for (size_t i = at; i < dash; ++i)
        if (!(name[i] >= '0' && name[i] <= '9') && !(name[i] >= 'a' && name[i] <= 'f')) return false;
    if (name[dash + 1] == '0' && name.size() != dash + 2) return false;
    uint32_t ordinal{};
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data() + dash + 1, end, ordinal);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}
// One seat on one graph. The portal derives the graph digest and seat ordinal
// from the admitted native roster. A player prefix can never name a service link.
inline bool play_link_name(const std::string& name) { return leased_link_name(name, "play"); }
// One run an account put on the shared graph (Meowdoku's /api/nodus/graph-link). The service derives the digest
// from the account and the run's label; the ordinal counts that account's runs.
inline bool run_link_name(const std::string& name) { return leased_link_name(name, "run"); }
// A graph-only link armed by the authenticated console: a Play seat or a run.
inline bool leased_link_name(const std::string& name) { return play_link_name(name) || run_link_name(name); }

struct LinkHostConfig {
    std::string id;                 // rows are <id>.control.send/.receive and <id>.bulk.send/.receive
    std::string prefix;             // /ws/link/<prefix>/{control,bulk}
    uint16_t port = 0;              // 0 = ephemeral
    Key key{};                      // ticket key of the issuing service
    uint64_t maximum_bulk_bytes = uint64_t(256) << 20;
};
struct LinkDialConfig {
    std::string id;
    DialTarget target;              // the loopback passage (LinkDialer), used when `wss` is false
    bool wss = false;               // dial with WinHTTP instead (WssDialer): wss:// or ws://, a name or an address
    WssTarget wss_target;
    bool udp = false;               // rendezvous at a broker, then direct UDP (nodus_link_udp.h); `target`, `wss_target`
    UdpTarget udp_target;           // and the tickets are unused
    TicketBytes control_ticket{}, bulk_ticket{};
    // With the link's own 32-byte key (wss and udp), the tickets are unused: this side signs what it needs for each dial
    // and dials again whenever the link closes, after 1 s, then twice as long each time up to 30 s. For UDP the key is the
    // broker's. Tensors waiting to be sent wait for the next connection.
    bool keyed = false;
    Key key{};
    // With `offered`, nothing else is needed: this link is the cable the peer of link `hub` offers under that name. Where
    // to dial and what opens it come over that hub, again for each connection (module_library/source/tools/link_hub.cpp).
    std::string hub, offered;
    uint64_t maximum_bulk_bytes = uint64_t(256) << 20;
};

class LinkEndpoint;   // the shared endpoint (module_library/source/tools/nodus_link_endpoint.h)

// Which of the four rows a LinkRow is.
enum class LinkRowRole : uint32_t { ControlSend = 0, ControlReceive = 1, BulkSend = 2, BulkReceive = 3 };
inline const char* link_row_suffix(LinkRowRole r) {
    switch (r) {
        case LinkRowRole::ControlSend: return ".control.send";
        case LinkRowRole::ControlReceive: return ".control.receive";
        case LinkRowRole::BulkSend: return ".bulk.send";
        default: return ".bulk.receive";
    }
}

// One row of the four. Source: module_library/source/tools/nodus_link.cpp. Saved state is the link id and the row's
// role. The endpoint is process state, handed over by the registration; a row made with no endpoint (the no-argument
// constructor, or a canvas-compiled copy) refuses in execute_stack.
class LinkRow final : public ITool {
public:
    LinkRow(std::string id, LinkRowRole role, std::shared_ptr<LinkEndpoint> ep);
    LinkRow();
    void configure(std::string id, LinkRowRole role);
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override;
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override;
    void shutdown() override {}
    void tick(double, HostAPI&) override;
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& context) override;
    int32_t port_count() const override { return 1; }
    ToolPortSpec port_spec(int32_t index) const override {
        if (index == 0) return {sends() ? ToolPortKind::Argument : ToolPortKind::Return, 1};
        return {};
    }
    // A sending row copies what it sends and never keeps or destroys it (tool_api.h ToolTensorRole): in a table with a
    // Returns row a sent tensor goes back to the mint, e.g. a volunteer cycle batch once it is on the wire. A receiving
    // row pops nothing.
    ToolTensorRole tensor_role() const override { return sends() ? ToolTensorRole::Borrower : ToolTensorRole::Owner; }

private:
    bool sends() const { return role_ == LinkRowRole::ControlSend || role_ == LinkRowRole::BulkSend; }
    bool bulk() const { return role_ == LinkRowRole::BulkSend || role_ == LinkRowRole::BulkReceive; }
    void send(RawStackFrame& stack, bool& accepted);
    void receive(RawStackFrame& stack);
    bool accept_control(uint64_t h);
    bool accept_bulk(uint64_t h);
    uint64_t control_tensor();
    std::string id_;
    LinkRowRole role_ = LinkRowRole::ControlSend;
    std::shared_ptr<LinkEndpoint> ep_;
};

enum class EndpointState : int32_t { Waiting = 0, Linked = 1, Closed = 2, Failed = 3 };
enum class EndpointTransport : int32_t { Unresolved = 0, Tcp = 1, Udp = 2 };
struct EndpointReport {
    EndpointState state = EndpointState::Waiting;
    LinkId connection{};                    // opaque identity shared by both ends of the current connection
    Role role = Role::Host;
    uint16_t listen_port = 0;
    uint64_t account = 0;
    LinkStats link;                         // of the current (or last) link
    uint64_t bulk_tensors_sent = 0, bulk_tensors_received = 0;
    uint64_t bulk_refused = 0;              // inputs restored: not linked, out queue full, too large, unreadable
    uint64_t control_refused = 0;           // inputs restored: not linked, not one packet, FIFO full
    uint64_t bulk_dropped = 0;              // arrivals that could not become a tensor (descriptor, create, size)
    uint64_t peers_refused = 0;             // a second peer while one is linked
    uint64_t buffer_out = uint64_t(64) << 20, buffer_in = uint64_t(64) << 20;   // the link's own buffer, bytes each way
    uint64_t held_out = 0, held_in = 0;     // what it holds of them now
    uint64_t pauses_sent = 0, pauses_received = 0;
    // Tensor bytes before packing and as sent, time spent packing in us; the same for what arrived. Then Stream::traffic.
    uint64_t raw_out = 0, wire_out = 0, pack_us = 0, raw_in = 0, wire_in = 0, unpack_us = 0;
    std::array<uint64_t, 4> traffic{};
    std::string reason;                     // why a wss dial failed (WinHTTP, TLS, pin), when it did
};

// What a link does to what it carries, each on its own and on every transport. -1 does as the peer does.
struct LinkOptions {
    int32_t pack = -1;                      // tensors go lossless and smaller where that is worth it (nodus_link_pack.h): 1, 0
    int32_t repair = -1;                    // one repair datagram for every so many, 1..64; 0 none. Only UDP can lose any:
                                            // TCP, under a web socket, sends again by itself and never shows a loss
    int32_t seal = 0;                       // 1: a web socket is sealed from end to end (nodus_link_seal.h) from its next
                                            // connection on. Both ends say so, or the side that offers it over a hub does
};

// What one side of a hub gives the other so that it can open a cable: where to dial, and what lets it in, once.
struct LinkIntroduction {
    uint8_t kind = 0;                       // 0 ws, 1 wss, 2 udp (a broker at host:port)
    std::string host, prefix;
    uint16_t port = 0;
    uint64_t expires_at = 0;
    LinkId link_id{};                       // udp
    Key key{};                              // udp: this rendezvous's key, not the broker's
    TicketBytes control{}, bulk{};          // ws, wss
    bool sealed = false;                    // ws, wss: `key` is then this connection's seal key
};
// How a cable stands at one end: bytes held out and in, pauses sent and received, tensors sent, received, refused, dropped.
struct LinkPeerState {
    EndpointState state = EndpointState::Waiting;
    std::array<uint64_t, 8> counts{};
};

// The 16 counters of nodus_headless_link_report, in its order (one definition: the report and the metrics row use it).
inline void link_report_counters(const EndpointReport& r, uint64_t out[16]) {
    const uint64_t v[16] = {r.listen_port, r.account, r.link.control_sent, r.link.control_received,
        r.link.bulk_bytes_sent, r.link.bulk_bytes_received, r.bulk_tensors_sent, r.bulk_tensors_received,
        r.control_refused, r.bulk_refused, r.bulk_dropped, r.peers_refused, r.link.control_read_stalls,
        r.link.bulk_read_stalls, r.link.protocol_violations, r.link.control_refused_full + r.link.bulk_refused_full};
    for (int i = 0; i < 16; ++i) out[i] = v[i];
}

// Registers <id>.control.send/.receive and <id>.bulk.send/.receive, and <id>.metrics (the metrics row bound to this link; also the generic
// "nodus.link.metrics", whose link comes from saved state; module_library/source/tools/link_metrics.cpp); the listener is open on return (port in report). False on refusal.
bool register_link_host(ToolRegistry& registry, LinkHostConfig config, uint16_t* listen_port = nullptr, std::string* error = nullptr);
bool register_link_dialer(ToolRegistry& registry, LinkDialConfig config, std::string* error = nullptr);
// Registers <id>.route: the row that keeps this hosted link's line "<name> 127.0.0.1:<port>" in the front's route map
// (module_library/source/tools/link_route.cpp). False on refusal.
bool register_link_route(ToolRegistry& registry, const std::string& id, const std::string& name, const std::string& map,
                         std::string* error = nullptr);
// State and counters of a registered endpoint (by the id given at registration).
bool link_endpoint_report(const std::string& id, EndpointReport* out);
EndpointTransport link_endpoint_transport(const std::string& id);
// Only the authenticated host console grants a play link. No lease is serialized.
bool arm_play_link(const std::string& id, const LinkId& link, uint64_t account, uint64_t expires_at, bool renew);
bool disarm_play_link(const std::string& id, const LinkId& link);
// The most bytes of tensors a link holds each way (EndpointReport::buffer_out, buffer_in), while it runs.
bool set_link_buffer(const std::string& id, uint64_t out, uint64_t in);
bool set_link_options(const std::string& id, const LinkOptions& options);
bool link_options(const std::string& id, LinkOptions* out);
// Renew a closed or failed ticket dialer on its original transport, peer and prefix.
bool renew_link_dialer(const std::string& id, const TicketBytes& control, const TicketBytes& bulk);
// The same for a link opened with a bare UDP rendezvous: its next one, at the same broker, prefix and role.
bool renew_link_udp_dialer(const std::string& id, const LinkId& link_id, uint64_t expires_at, const Key& key);
// Hubs. A hosted link, or one kept at a UDP broker as the host, may be offered over the hub of link `hub`, dialed at kind
// host:port; no other link is ever introduced there.
bool offer_link(const std::string& id, const std::string& hub, uint8_t kind, const std::string& host, uint16_t port);
bool link_introduction(const std::string& hub, const std::string& id, LinkIntroduction* out);   // a fresh one, if offered
std::vector<std::string> links_wanted(const std::string& hub);     // names to ask the peer for now
void introduce_link(const std::string& hub, const std::string& name, const LinkIntroduction& to);
void link_refused(const std::string& hub, const std::string& name);
std::vector<std::pair<std::string, LinkPeerState>> hub_links(const std::string& hub);   // by the name both sides know
void set_link_peer_state(const std::string& hub, const std::string& name, const LinkPeerState& state);
bool link_peer_state(const std::string& id, LinkPeerState* out);   // what the other end last said of this cable
// The meta-edge channel group the NEXT "<id>.metrics" row created for this link starts with (0 = none, the default):
// the row then appends the meta-edge observations of that channel to its samples (module_library/source/tools/link_metrics.cpp).
// A row already created keeps its own (saved state); a canvas-loaded copy takes it from its saved state.
void set_link_metrics_channel(const std::string& id, int32_t channel);
// Forget the endpoint and unregister both rows; live rows keep their endpoint until they are destroyed.
void unregister_link(ToolRegistry& registry, const std::string& id);
// Ends link `id` for good and forgets it: its connection closed, its listener or dialler gone, its offer withdrawn from
// its hub, its rows' tools unregistered. Rows already in tables go on holding the ended endpoint, and do nothing. False
// if there is no such link.
bool close_link(ToolRegistry& registry, const std::string& id);
// The rows that belong to no one link (returns, trash, graph records, workers, work shift, kit planter, bytes as tensors): registered with the
// first link, and by whoever lays one of them where no link has been opened.
void register_shared_rows(ToolRegistry& registry);

}  // namespace nodus::link
