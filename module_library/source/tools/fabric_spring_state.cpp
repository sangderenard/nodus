// fabric_spring_state: the fabric spring card's program row (include/fabric_spring_card.h), one stateful table's row.
// The host code of turing src/compiler/spring_network_nodus_row.cpp.in is carried over unchanged in meaning: configure
// validation, the per-substep dt/contact/gather preparation, the finite check and feedback, freeze, substeps, floor and
// tabletop contact, and NFAB UDP frames. What changed is where the state lives and who runs the law: the state is the
// fields of the table's object, the law is the table's cpu_fabric_dispatch row (object mode), and the substeps are the
// table's flow loop going round that row. The row reaches no library, no registry and no pipeline; it takes a command
// tensor from port 0 and answers on port 1, a tick at a time.
// The row tool's source, in the module library: the Menu lists it, the canvas compiler inlines it, it builds as its own
// plugin DLL. Its setting (id) is its saved state (serialize/deserialize); a row on a table without the card's class
// refuses. The UDP frames go out over Winsock on Windows and BSD sockets elsewhere (the platform region).
#include "fabric_spring_card.h"

#include "common/tensors/abstraction/tensor_abi.h"

// ---- platform region: sockets and calling convention (the only OS calls in this file) ----
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")   // the plugin build names no libraries of its own
#endif
namespace {
namespace platform {
using socket_handle = SOCKET;
constexpr socket_handle kInvalidSocket = INVALID_SOCKET;
inline bool network_start() { WSADATA data{}; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }
inline void network_stop() { WSACleanup(); }
inline void close_socket(socket_handle s) { closesocket(s); }
inline void set_nonblocking(socket_handle s) { u_long nonblocking = 1; ioctlsocket(s, FIONBIO, &nonblocking); }
inline int send_datagram(socket_handle s, const void* data, size_t bytes, const sockaddr* to, int to_bytes) {
    return sendto(s, static_cast<const char*>(data), static_cast<int>(bytes), 0, to, to_bytes);
}
} // namespace platform
}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
namespace {
namespace platform {
using socket_handle = int;
constexpr socket_handle kInvalidSocket = -1;
inline bool network_start() { return true; }
inline void network_stop() {}
inline void close_socket(socket_handle s) { ::close(s); }
inline void set_nonblocking(socket_handle s) {
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
}
inline int send_datagram(socket_handle s, const void* data, size_t bytes, const sockaddr* to, int to_bytes) {
    return static_cast<int>(sendto(s, data, bytes, MSG_NOSIGNAL, to, static_cast<socklen_t>(to_bytes)));
}
} // namespace platform
}
#endif
// ---- end platform region ----

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace nodus::gpu {
namespace {

constexpr std::uint32_t kRowSettingsMagic = 0x31525346, kRowSettingsVersion = 2;
constexpr std::int64_t kIdle = 0, kAwaitLaw = 2;   // the card's phase field

// The card's fields, bound for one pass of the row (null where the table's class has none: the row then refuses).
struct Card {
    double *col[26]{}, *committed_p = nullptr, *committed_v = nullptr, *contact = nullptr, *slice_dt = nullptr, *tick_dt = nullptr,
           *max_dt = nullptr, *done = nullptr, *ask = nullptr;
    std::uint32_t* neighbor_table = nullptr;
    std::uint64_t *fabric_ids = nullptr, *frame = nullptr;
    std::int64_t *substeps = nullptr, *steps_left = nullptr, *ready = nullptr, *frozen = nullptr, *phase = nullptr, *publish = nullptr;
    // Named columns of the law's buffers.
    double* anchor() const { return col[0]; }       double* enabled() const { return col[1]; }
    double* height() const { return col[2]; }       double* dt_column() const { return col[4]; }
    double* occupied() const { return col[15]; }    double* position() const { return col[17]; }
    double* velocity() const { return col[23]; }    double* next_position() const { return col[24]; }
    double* next_velocity() const { return col[25]; }

    bool bind(const ToolTableObject& object) {
        auto find = [&](const char* name, const char* storage, std::uint64_t count) -> void* {
            std::uint64_t have = 0;
            const char* kind = nullptr;
            void* p = object.field(object.host, name, &have, &kind);
            return p && kind && std::strcmp(kind, storage) == 0 && have >= count ? p : nullptr;
        };
        auto f64 = [&](const char* name, std::uint64_t count) { return static_cast<double*>(find(name, "float64", count)); };
        auto i64 = [&](const char* name) { return static_cast<std::int64_t*>(find(name, "int64", 1)); };
        bool ok = true;
        for (std::size_t i = 0; i < 26; ++i) ok &= (col[i] = f64(kFabricLawColumns[i], kFabricBatch)) != nullptr;
        ok &= (committed_p = f64("committed_position", kFabricBatch)) != nullptr;
        ok &= (committed_v = f64("committed_velocity", kFabricBatch)) != nullptr;
        ok &= (neighbor_table = static_cast<std::uint32_t*>(find("neighbor_table", "uint32", std::uint64_t(kFabricNodeSlots) * 4))) != nullptr;
        ok &= (contact = f64("contact", 8)) != nullptr;
        ok &= (fabric_ids = static_cast<std::uint64_t*>(find("fabric_ids", "uint64", kFabricNetworks))) != nullptr;
        ok &= (frame = static_cast<std::uint64_t*>(find("frame", "uint64", 1))) != nullptr;
        ok &= (slice_dt = f64("slice_dt", 1)) != nullptr;
        ok &= (tick_dt = f64("tick_dt", 1)) != nullptr;
        ok &= (max_dt = f64("max_dt", 1)) != nullptr;
        ok &= (done = f64("spring_done", 1)) != nullptr;
        ok &= (ask = f64("spring_ask", 1)) != nullptr;
        ok &= (substeps = i64("substeps")) != nullptr;
        ok &= (steps_left = i64("steps_left")) != nullptr;
        ok &= (ready = i64("ready")) != nullptr;
        ok &= (frozen = i64("frozen")) != nullptr;
        ok &= (phase = i64("phase")) != nullptr;
        ok &= (publish = i64("publish")) != nullptr;
        return ok;
    }
};

class FabricSpringRow final : public ITool {
public:
    FabricSpringRow() = default;   // made with no arguments; its id comes from the saved state
    // Saved state: the row's setting (magic "FSR1", version 2, id).
    bool serialize(OutputArchive& out) const override { return FabricSpringRowSettings{id_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        std::uint32_t magic = 0, version = 0, size = 0;
        if (!in.read(&magic, sizeof(magic)) || !in.read(&version, sizeof(version)) || magic != kRowSettingsMagic ||
            version != kRowSettingsVersion || !in.read(&size, sizeof(size)) || size > 4096) return false;
        std::string id(size, '\0');
        if (size && !in.read(id.data(), size)) return false;
        id_ = std::move(id);
        return true;
    }
    ~FabricSpringRow() override { shutdown(); }
    const char* id_cstr() const noexcept override { return id_.empty() ? "fabric_spring_state" : id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Batched spring sheets and ropes"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "command", sizeof(std::uint64_t)};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .5f, "answer", sizeof(std::uint64_t)};
        return {};
    }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
        if (platform::network_start()) {
            winsock_ = true;
            const char* host = std::getenv("NODUS_FABRIC_UDP_HOST");
            const char* port = std::getenv("NODUS_FABRIC_UDP_PORT");
            addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM; hints.ai_protocol = IPPROTO_UDP;
            addrinfo* addresses = nullptr;
            if (getaddrinfo(host && *host ? host : "239.255.78.68", port && *port ? port : "48768", &hints, &addresses) == 0) {
                socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                if (socket_ != platform::kInvalidSocket && addresses->ai_addrlen <= sizeof(destination_)) {
                    std::memcpy(&destination_, addresses->ai_addr, addresses->ai_addrlen);
                    destination_bytes_ = int(addresses->ai_addrlen);
                    platform::set_nonblocking(socket_);
                    int ttl = 4; setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));
                }
                freeaddrinfo(addresses);
            }
        }
    }
    void shutdown() override {
        if (socket_ != platform::kInvalidSocket) { platform::close_socket(socket_); socket_ = platform::kInvalidSocket; }
        if (winsock_) { platform::network_stop(); winsock_ = false; }
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    // One pass of the table's loop. Idle: take a command if one waits and the answer has room, or end the loop (done).
    // Mid tick: the law has just run over the columns prepare left; check it, take the next substep or commit and answer.
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        Card card;
        if (!context.object || !context.row_ports || !card.bind(*context.object)) return;
        const auto& port = *context.row_ports;
        *card.ask = 0;
        if (*card.phase == kIdle) {
            *card.done = 1;
            std::uint64_t handle = 0;
            std::size_t used = 0;
            context.succeeded = true;
            if (!port.can_publish(port.host, 1, 1) || !port.consume(port.host, 0, &handle, sizeof(handle), &used) ||
                used != sizeof(handle) || !handle) return;
            *card.done = 0;
            // The command stays the sender's: it destroys it with the answer's arrival.
            if (!command(card, port, handle)) { *card.done = 1; *card.phase = kIdle; }
            return;
        }
        // The law has run: its outputs are the substep's result.
        context.succeeded = true;
        *card.done = 0;
        if (!feedback(card)) {
            std::fprintf(stderr, "[spring] a substep left the law's outputs not finite; tick refused, state kept\n");
            *card.phase = kIdle; *card.done = 1;
            return;
        }
        --*card.steps_left;
        advance(card, port);
    }

private:
    // ---- commands ---------------------------------------------------------------------------------------------------
    bool command(Card& card, const ToolRowPortAccess& port, std::uint64_t input) {
        NodusTensorDesc description{};
        if (nodus_tensor_describe(input, &description) != NODUS_OK || description.dtype != NODUS_DTYPE_F64) return false;
        *card.publish = 1;
        const bool config = description.rank == 3 && description.shape[0] == kFabricNetworks && description.shape[1] == kFabricNodes &&
                            description.shape[2] == kFabricFields;
        bool answer = false;   // the command is answered now (every command but a tick that runs the law)
        if (config) { if (!configure(card, input)) return false; answer = true; }
        else if (!*card.ready) return false;
        else if (description.rank == 0) return begin_tick(card, port, input);
        else if (description.rank == 2 && description.shape[0] == 6 && description.shape[1] == std::uint64_t(kFabricBatch))
            return rails(card, port, input);
        else if (description.rank == 1 && description.shape[0] == 2) { if (!control(card, input)) return false; answer = true; }
        else if (description.rank == 1 && description.shape[0] == 6) {
            if (!table_contact(card, input)) return false;
            *card.publish = 0; answer = true;
        } else return false;
        if (answer) reply(card, port);
        return true;
    }
    bool configure(Card& card, std::uint64_t input) {
        std::vector<double> source(std::size_t(kFabricNodeSlots) * kFabricFields);
        if (nodus_tensor_read(input, 0, source.data(), source.size() * sizeof(double)) != int64_t(source.size() * sizeof(double))) return false;
        double limit = 1e9;
        std::array<std::uint64_t, kFabricNetworks> fabric_ids{};
        for (int net = 0; net < kFabricNetworks; net++) {
            const double identity = source[(net * kFabricNodes) * kFabricFields + 37];
            if (!std::isfinite(identity) || identity < 0 || identity > 9007199254740991.0 || identity != std::floor(identity)) return false;
            fabric_ids[net] = std::uint64_t(identity);
            bool active = false; for (int node = 0; node < kFabricNodes; node++) active |= source[(net * kFabricNodes + node) * kFabricFields + 6] != 0;
            if (active) {
                if (!fabric_ids[net]) return false;
                for (int earlier = 0; earlier < net; earlier++) {
                    bool earlier_active = false;
                    for (int node = 0; node < kFabricNodes; node++) earlier_active |= source[(earlier * kFabricNodes + node) * kFabricFields + 6] != 0;
                    if (earlier_active && fabric_ids[earlier] == fabric_ids[net]) return false;
                }
            }
        }
        for (int node = 0; node < kFabricNodeSlots; node++) {
            const double* row = source.data() + node * kFabricFields;
            for (int field = 0; field < kFabricFields; field++) if (!std::isfinite(row[field])) return false;
            if ((row[6] != 0 && row[6] != 1) || (row[7] != 0 && row[7] != 1 && row[7] != 2) || row[11] < 0 || row[12] < 0 || row[13] < 0) return false;
            int degree = 0;
            for (int edge = 0; edge < 4; edge++) {
                if (row[33 + edge] != 0 && row[33 + edge] != 1) return false;
                if (row[33 + edge]) {
                    const int index = int(row[17 + edge]);
                    if (row[17 + edge] != index || index < 0 || index >= kFabricNodes) return false;
                    degree++;
                }
            }
            if (row[6] && !row[7] && degree && row[12] && row[11]) limit = std::min(limit, 1 / std::sqrt(2.0 * degree * row[12] * row[11]));
        }
        // Validated whole: the columns are rewritten, none before.
        for (std::size_t i = 0; i < 26; ++i) std::fill(card.col[i], card.col[i] + kFabricBatch, 0.0);
        for (int node = 0; node < kFabricNodeSlots; node++) {
            const double* row = source.data() + node * kFabricFields;
            const int net = node / kFabricNodes;
            for (int edge = 0; edge < 4; edge++) card.neighbor_table[node * 4 + edge] = std::uint32_t(net * kFabricNodes + (row[33 + edge] ? int(row[17 + edge]) : 0));
            for (int axis = 0; axis < kFabricAxes; axis++) {
                const int lane = node * kFabricAxes + axis;
                card.col[17][lane] = row[axis]; card.col[23][lane] = row[3 + axis];
                card.col[0][lane] = row[8 + axis]; card.col[3][lane] = row[13];
                card.col[9][lane] = row[14 + axis]; card.col[10][lane] = row[11];
                card.col[15][lane] = row[6]; card.col[16][lane] = (row[7] == 2 ? (axis == 0 ? 0 : 1) : row[7]);
                card.col[22][lane] = row[12];
                for (int edge = 0; edge < 4; edge++) { card.col[5 + edge][lane] = row[33 + edge]; card.col[18 + edge][lane] = row[21 + edge * 3 + axis]; }
            }
        }
        std::fill(card.contact, card.contact + 8, 0.0);
        *card.slice_dt = 0.0;
        std::memcpy(card.committed_p, card.col[17], kFabricBatch * sizeof(double));
        std::memcpy(card.committed_v, card.col[23], kFabricBatch * sizeof(double));
        for (int net = 0; net < kFabricNetworks; net++) card.fabric_ids[net] = fabric_ids[net];
        *card.max_dt = limit; *card.frozen = 0; *card.ready = 1;
        if (*card.substeps < 1) *card.substeps = 1;
        return true;
    }
    // A tick with its rails: row 0 holds dt in its first element; rows 1..5 the anchor (column 0) and the four rest
    // offsets (18..21), one value per node axis, NaN where the column keeps its value.
    bool rails(Card& card, const ToolRowPortAccess& port, std::uint64_t input) {
        std::vector<double> all(std::size_t(6) * kFabricBatch);
        const auto bytes = int64_t(all.size() * sizeof(double));
        if (nodus_tensor_read(input, 0, all.data(), bytes) != bytes) return false;
        constexpr int bindings[5] = {0, 18, 19, 20, 21};
        for (int row = 0; row < 5; ++row) {
            const double* given = all.data() + std::size_t(row + 1) * kFabricBatch;
            double* column = card.col[bindings[row]];
            for (int i = 0; i < kFabricBatch; ++i) if (!std::isnan(given[i])) column[i] = given[i];
        }
        return start_tick(card, port, all[0]);
    }
    bool begin_tick(Card& card, const ToolRowPortAccess& port, std::uint64_t input) {
        double dt = 0;
        if (nodus_tensor_read(input, 0, &dt, sizeof(dt)) != sizeof(dt)) return false;
        return start_tick(card, port, dt);
    }
    // One schedule per tick: begin, (prepare, law, feedback) per substep, commit; the law is the table's own row.
    bool start_tick(Card& card, const ToolRowPortAccess& port, double dt) {
        const std::int64_t selected = std::max<std::int64_t>(1, *card.substeps);
        if (!std::isfinite(dt) || dt <= 0 || dt / double(selected) > *card.max_dt) return false;
        if (*card.frozen) { *card.publish = 0; reply(card, port); return true; }
        *card.tick_dt = dt;
        *card.slice_dt = dt / double(selected);
        std::memcpy(card.position(), card.committed_p, kFabricBatch * sizeof(double));    // begin
        std::memcpy(card.velocity(), card.committed_v, kFabricBatch * sizeof(double));
        *card.steps_left = selected;
        advance(card, port);
        return true;
    }
    bool control(Card& card, std::uint64_t input) {
        double command[2]{};
        if (nodus_tensor_read(input, 0, command, sizeof(command)) != sizeof(command)) return false;
        if (command[0] == 3) {
            if (!std::isfinite(command[1]) || command[1] < 1 || command[1] > 128 || command[1] != std::floor(command[1])) return false;
            *card.substeps = std::int64_t(command[1]); return true;
        }
        if (command[0] == 4) return std::isfinite(command[1]) && command[1] >= 0 && command[1] <= 8;   // the CPU law has no adaptive target
        if (command[0] == 5) {
            if (!std::isfinite(command[1])) return false;
            card.contact[1] = command[1]; card.contact[0] = 1.0; return true;
        }
        if (command[0] != 1 || (command[1] != 0 && command[1] != 1)) return false;
        *card.frozen = command[1] == 1 ? 1 : 0;
        return true;
    }
    bool table_contact(Card& card, std::uint64_t input) {
        double command[6]{};
        if (nodus_tensor_read(input, 0, command, sizeof(command)) != sizeof(command) || command[0] != 2 ||
            !std::all_of(command + 1, command + 6, [](double x) { return std::isfinite(x); }) || !(command[2] < command[3]) || !(command[4] < command[5])) return false;
        card.contact[2] = 1.0; card.contact[3] = command[1]; card.contact[4] = command[2]; card.contact[5] = command[3];
        card.contact[6] = command[4]; card.contact[7] = command[5];
        return true;
    }

    // ---- the tick's stages ------------------------------------------------------------------------------------------
    // The next substep: prepare and ask for the law, or, with none left, commit and answer.
    void advance(Card& card, const ToolRowPortAccess& port) {
        if (*card.steps_left > 0) {
            prepare(card);
            *card.ask = 1; *card.done = 0; *card.phase = kAwaitLaw;
            return;
        }
        std::memcpy(card.committed_p, card.position(), kFabricBatch * sizeof(double));     // commit
        std::memcpy(card.committed_v, card.velocity(), kFabricBatch * sizeof(double));
        *card.phase = kIdle; *card.done = 1;
        reply(card, port);
    }
    void prepare(Card& card) {
        const double* contact = card.contact;
        const double* position = card.position();
        double *enabled = card.enabled(), *height = card.height();
        const bool floor_on = contact[0] != 0, table_on = contact[2] != 0;
        std::fill(card.dt_column(), card.dt_column() + kFabricBatch, *card.slice_dt);
        std::fill(enabled, enabled + kFabricBatch, 0.0);
        std::fill(height, height + kFabricBatch, 0.0);
        if (floor_on || table_on) for (int node = 0; node < kFabricNodeSlots; node++) {
            const int lane = node * kFabricAxes;
            if (floor_on) { enabled[lane + 1] = 1; height[lane + 1] = contact[1]; }
            if (table_on && position[lane] >= contact[4] && position[lane] <= contact[5] &&
                position[lane + 2] >= contact[6] && position[lane + 2] <= contact[7]) { enabled[lane + 1] = 1; height[lane + 1] = contact[3]; }
        }
        for (int node = 0; node < kFabricNodeSlots; node++) for (int e = 0; e < 4; e++) {
            const int other = int(card.neighbor_table[node * 4 + e]);
            const double* mask = card.col[5 + e];
            double* neighbor = card.col[11 + e];
            for (int axis = 0; axis < kFabricAxes; axis++)
                neighbor[node * kFabricAxes + axis] = mask[node * kFabricAxes + axis] ? position[other * kFabricAxes + axis] : 0;
        }
        // A law that did not run leaves these as they are: not finite, which the feedback refuses.
        std::fill(card.next_position(), card.next_position() + kFabricBatch, std::numeric_limits<double>::quiet_NaN());
        std::fill(card.next_velocity(), card.next_velocity() + kFabricBatch, std::numeric_limits<double>::quiet_NaN());
    }
    bool feedback(Card& card) {
        const double *np = card.next_position(), *nv = card.next_velocity();
        for (int i = 0; i < kFabricBatch; i++) if (!std::isfinite(np[i]) || !std::isfinite(nv[i])) return false;
        std::memcpy(card.position(), np, kFabricBatch * sizeof(double));
        std::memcpy(card.velocity(), nv, kFabricBatch * sizeof(double));
        return true;
    }

    // ---- the answer: the committed positions, F64 [8,256,3], on port 1; then the frame on the wire ------------------------
    void reply(Card& card, const ToolRowPortAccess& port) {
        std::uint64_t shape[3] = {kFabricNetworks, kFabricNodes, kFabricAxes};
        const auto output = nodus_tensor_create(NODUS_DTYPE_F64, 3, shape);
        if (!output) return;
        if (nodus_tensor_write(output, 0, card.committed_p, kFabricBatch * sizeof(double)) != kFabricBatch * int64_t(sizeof(double)) ||
            !port.publish(port.host, 1, &output, sizeof(output))) {
            nodus_tensor_destroy(output);
            return;
        }
        if (*card.publish) publish(card);
    }
    void publish(Card& card) {
        if (socket_ == platform::kInvalidSocket || !destination_bytes_) return;
        const double* positions = card.committed_p;
        const double* occupied = card.occupied();
        // NFAB v1 little-endian: 32-byte header, then up to 48 (node id, xyz) pairs.
        const std::uint64_t frame = ++*card.frame;
        for (int net = 0; net < kFabricNetworks; net++) {
            int active = 0; for (int node = 0; node < kFabricNodes; node++) if (occupied[(net * kFabricNodes + node) * kFabricAxes]) active++;
            if (!active) continue;
            const std::uint16_t chunks = std::uint16_t((active + 47) / 48);
            int emitted = 0, chunk = 0;
            while (emitted < active) {
                std::array<std::uint8_t, 800> packet{}; std::size_t size = 0;
                auto append = [&](const void* data, std::size_t bytes) { std::memcpy(packet.data() + size, data, bytes); size += bytes; };
                const std::uint32_t magic = 0x4241464e; const std::uint16_t version = 1, header = 32;
                const std::uint16_t part = std::uint16_t(chunk++), reserved = *card.frozen ? 1 : 0;
                append(&magic, 4); append(&version, 2); append(&header, 2); append(&frame, 8);
                append(&card.fabric_ids[net], 8); append(&part, 2); append(&chunks, 2);
                const std::size_t count_offset = size; append(&reserved, 2); append(&reserved, 2);
                std::uint16_t count = 0; int skip = emitted;
                for (int node = 0; node < kFabricNodes && count < 48; node++) {
                    const int lane = (net * kFabricNodes + node) * kFabricAxes;
                    if (!occupied[lane]) continue;
                    if (skip > 0) { --skip; continue; }
                    const std::uint32_t id = std::uint32_t(node);
                    const float vector[3] = {float(positions[lane]), float(positions[lane + 1]), float(positions[lane + 2])};
                    append(&id, 4); append(vector, sizeof(vector)); count++;
                }
                std::memcpy(packet.data() + count_offset, &count, 2);
                emitted += count;
                platform::send_datagram(socket_, packet.data(), size, reinterpret_cast<const sockaddr*>(&destination_), destination_bytes_);
            }
        }
    }

    std::string id_;
    bool winsock_ = false;
    platform::socket_handle socket_ = platform::kInvalidSocket;
    sockaddr_storage destination_{};
    int destination_bytes_ = 0;
};

}  // namespace
}  // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::FabricSpringRow(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
