// http_upload_page: native single-duty HTTP upload form row for a configurable rack server.
// Patterned directly on graph_page.cpp (non-blocking loopback sockets, serialized ROW_STATE, never steps the graph)
// and file_read.cpp (atomic hidden-file staging + rename so nodus.file.read picks up each completed upload once).
//
//   GET  /         plain HTML form (<form method="POST" action="/upload" enctype="multipart/form-data">)
//   POST /upload   accepts multipart/form-data or raw file bytes, writes atomically into the configured inbox folder,
//                  and publishes the accepted filename as a U8 [n] tensor handle on pin 0 ("arrivals").
//   GET  /status   JSON status: {"port":..., "inbox":..., "accepted":..., "last_file":...}
#include "contract_listener.h"
#include "nodus_link.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#if defined(_WIN32)
#pragma comment(lib, "ws2_32.lib")
#endif

namespace nodus::net {

namespace fs = std::filesystem;

#if defined(__cpp_char8_t)
inline std::string utf8_of(const fs::path& p) { const auto u = p.u8string(); return std::string(u.begin(), u.end()); }
inline fs::path path_of_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
#else
inline std::string utf8_of(const fs::path& p) { return p.u8string(); }
inline fs::path path_of_utf8(const std::string& s) { return fs::u8path(s); }
#endif

class HttpUploadPageTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    using Bytes = std::shared_ptr<const std::string>;
public:
    ~HttpUploadPageTool() override { close(); }
    const char* id_cstr() const noexcept override { return "nodus.http.upload_page"; }
    const char* name_cstr() const noexcept override { return "HTTP file upload page"; }

    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0] != '\0') {
            FileInputArchive in(ctx.serialized_path);
            if (in.ok()) deserialize(in);
        }
    }
    void shutdown() override { close(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    // Saved as text:
    //   nodus http upload 1
    //   port <1..65535>
    //   max_bytes <bytes>
    //   inbox <utf-8 folder path>
    //   title <optional page title>
    bool serialize(OutputArchive& out) const override {
        const std::string all =
            "nodus http upload 1\n"
            "port " + std::to_string(port_) + "\n"
            "max_bytes " + std::to_string(max_bytes_) + "\n"
            "inbox " + inbox_utf8_ + "\n"
            "title " + title_ + "\n";
        const uint64_t n = all.size();
        return out.write(&n, sizeof(n)) && out.write(all.data(), all.size());
    }

    bool deserialize(InputArchive& in) override {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n > 16384) return false;
        std::string all(size_t(n), '\0');
        if (!in.read(all.data(), all.size())) return false;
        int new_port = 0;
        uint64_t new_max = 32ull << 20;
        std::string new_inbox;
        std::string new_title = "Machine Sim Rack Upload";
        size_t pos = 0;
        auto next_line = [&](std::string& line) -> bool {
            if (pos >= all.size()) return false;
            const auto nl = all.find('\n', pos);
            if (nl == std::string::npos) { line = all.substr(pos); pos = all.size(); }
            else { line = all.substr(pos, nl - pos); pos = nl + 1; }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        };
        std::string line;
        if (!next_line(line) || line != "nodus http upload 1") return false;
        while (next_line(line)) {
            if (line.rfind("port ", 0) == 0) {
                const long p = std::strtol(line.c_str() + 5, nullptr, 10);
                if (p < 1 || p > 65535) return false;
                new_port = int(p);
            } else if (line.rfind("max_bytes ", 0) == 0) {
                const unsigned long long m = std::strtoull(line.c_str() + 10, nullptr, 10);
                if (m < 1024 || m > (256ull << 20)) return false;
                new_max = uint64_t(m);
            } else if (line.rfind("inbox ", 0) == 0) {
                new_inbox = line.substr(6);
            } else if (line.rfind("title ", 0) == 0) {
                new_title = line.substr(6);
            }
        }
        if (new_port <= 0 || new_inbox.empty()) return false;
        if (new_port != port_) close();
        port_ = new_port;
        max_bytes_ = new_max;
        inbox_utf8_ = std::move(new_inbox);
        inbox_ = path_of_utf8(inbox_utf8_);
        title_ = new_title.empty() ? "Machine Sim Rack Upload" : std::move(new_title);
        return true;
    }

    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        // Pin 0: accepted filename (U8 tensor handle) whenever an upload completes.
        // Pin 1: optional inbox reconfiguration path (U8 tensor handle) from the server's REST chip.
        if (i == 0) return {ToolPortKind::Return, 1.f, .35f, "arrivals", sizeof(uint64_t)};
        if (i == 1) return {ToolPortKind::Argument, 0.f, .65f, "inbox_path", sizeof(uint64_t)};
        return {};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (ctx.row_ports) {
            reconfigure(*ctx.row_ports);
            flush_arrivals(*ctx.row_ports);
        }
        if (!port_ || inbox_utf8_.empty()) return;
        listen_here();
        serve();
        if (ctx.row_ports) flush_arrivals(*ctx.row_ports);
    }

private:
    static constexpr size_t most_visits = 32, most_head = 16384, most_a_turn = 4u << 20;
    static constexpr auto patience = std::chrono::seconds(30);

    struct Visit {
        SOCKET s = INVALID_SOCKET;
        Clock::time_point came{};
        std::string head;
        std::string body_in;
        bool head_done = false;
        size_t expected_body = 0;
        std::string answer;
        Bytes body_out;
        size_t sent = 0;
    };

    int port_ = 0;
    uint64_t max_bytes_ = 32ull << 20;
    std::string inbox_utf8_;
    fs::path inbox_;
    std::string title_ = "Machine Sim Rack Upload";
    SOCKET listener_ = INVALID_SOCKET;
    Clock::time_point retry_{};
    bool refused_ = false;
    std::vector<Visit> visits_;
    uint64_t accepted_ = 0;
    std::string last_file_;
    std::deque<std::string> pending_arrivals_;

    void close() {
        for (auto& v : visits_) contracts::platform::close_socket(v.s);
        visits_.clear();
        if (listener_ != INVALID_SOCKET) contracts::platform::close_socket(listener_);
        listener_ = INVALID_SOCKET;
    }

    void reconfigure(const ToolRowPortAccess& ports) {
        if (!ports.consume) return;
        uint64_t h = 0;
        size_t n = 0;
        while (ports.consume(ports.host, 1, &h, sizeof(h), &n) && n == sizeof(h) && h) {
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(h, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 &&
                desc.rank == 1 && desc.shape[0] > 0 && desc.shape[0] <= 4096) {
                std::string path(size_t(desc.shape[0]), '\0');
                if (nodus_tensor_read(h, 0, path.data(), path.size()) == int64_t(path.size())) {
                    while (!path.empty() && (path.back() == '\0' || path.back() == '\r' || path.back() == '\n')) path.pop_back();
                    if (!path.empty()) {
                        inbox_utf8_ = path;
                        inbox_ = path_of_utf8(inbox_utf8_);
                    }
                }
            }
            nodus_tensor_destroy(h);
            h = 0;
        }
    }

    void flush_arrivals(const ToolRowPortAccess& ports) {
        if (!ports.publish || !ports.can_publish) return;
        if (ports.connected && !ports.connected(ports.host, 0)) {
            while (pending_arrivals_.size() > 64) pending_arrivals_.pop_front();
            return;
        }
        while (!pending_arrivals_.empty() && ports.can_publish(ports.host, 0, 1)) {
            const std::string& name = pending_arrivals_.front();
            const uint64_t shape[1] = {name.size()};
            uint64_t h = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (!h) break;
            if (nodus_tensor_write(h, 0, name.data(), name.size()) != int64_t(name.size()) ||
                !ports.publish(ports.host, 0, &h, sizeof(h))) {
                nodus_tensor_destroy(h);
                break;
            }
            pending_arrivals_.pop_front();
        }
    }

    void listen_here() {
        if (listener_ != INVALID_SOCKET || Clock::now() < retry_) return;
        contracts::ensure_sockets();
        const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(contracts::listen_here(uint16_t(port_)));
        if (s != INVALID_SOCKET && contracts::platform::reuse_listen_port(s) &&
            bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
            listen(s, 16) == 0 && contracts::platform::set_nonblocking(s)) {
            listener_ = s;
            refused_ = false;
            return;
        }
        if (s != INVALID_SOCKET) contracts::platform::close_socket(s);
        if (!refused_) std::fprintf(stderr, "[http upload page] port %d is taken; waiting\n", port_);
        refused_ = true;
        retry_ = Clock::now() + std::chrono::seconds(2);
    }

    void serve() {
        while (listener_ != INVALID_SOCKET && visits_.size() < most_visits) {
            const SOCKET c = accept(listener_, nullptr, nullptr);
            if (c == INVALID_SOCKET) break;
            if (!contracts::platform::set_nonblocking(c)) { contracts::platform::close_socket(c); continue; }
            visits_.push_back({c, Clock::now()});
        }
        for (size_t i = 0; i < visits_.size();) {
            if (!attend(visits_[i])) { ++i; continue; }
            contracts::platform::close_socket(visits_[i].s);
            visits_.erase(visits_.begin() + ptrdiff_t(i));
        }
    }

    static std::string lower_ascii(std::string s) {
        for (char& c : s) c = char(std::tolower(uint8_t(c)));
        return s;
    }

    static std::string header_value(const std::string& head, const std::string& key_lower) {
        size_t pos = head.find("\r\n");
        while (pos != std::string::npos) {
            pos += 2;
            const auto end = head.find("\r\n", pos);
            if (end == std::string::npos || end == pos) break;
            const auto colon = head.find(':', pos);
            if (colon != std::string::npos && colon < end) {
                if (lower_ascii(head.substr(pos, colon - pos)) == key_lower) {
                    size_t v = colon + 1;
                    while (v < end && (head[v] == ' ' || head[v] == '\t')) ++v;
                    return head.substr(v, end - v);
                }
            }
            pos = end;
        }
        return {};
    }

    static std::string html_escape(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (c == '&') out += "&amp;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else if (c == '"') out += "&quot;";
            else out += c;
        }
        return out;
    }

    static std::string json_escape(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (c == '\\') out += "\\\\";
            else if (c == '"') out += "\\\"";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (uint8_t(c) >= 32) out += c;
        }
        return out;
    }

    static std::string sanitize_filename(const std::string& raw) {
        std::string base = raw;
        const auto slash = base.find_last_of("/\\");
        if (slash != std::string::npos) base = base.substr(slash + 1);
        std::string out;
        for (char c : base) {
            const unsigned char u = uint8_t(c);
            if (std::isalnum(u) || c == '.' || c == '-' || c == '_') out += c;
            else out += '_';
            if (out.size() >= 96) break;
        }
        while (!out.empty() && out.front() == '.') out.erase(out.begin());
        return out.empty() ? "upload.bin" : out;
    }

    static bool extract_multipart_file(const std::string& content_type, const std::string& body,
                                       std::string& filename_out, std::string_view& data_out) {
        const auto bpos = lower_ascii(content_type).find("boundary=");
        if (bpos == std::string::npos) return false;
        std::string boundary = content_type.substr(bpos + 9);
        const auto semi = boundary.find(';');
        if (semi != std::string::npos) boundary.resize(semi);
        while (!boundary.empty() && (boundary.front() == ' ' || boundary.front() == '"')) boundary.erase(boundary.begin());
        while (!boundary.empty() && (boundary.back() == ' ' || boundary.back() == '"' || boundary.back() == '\r')) boundary.pop_back();
        if (boundary.empty()) return false;

        const std::string marker = "--" + boundary;
        size_t pos = body.find(marker);
        while (pos != std::string::npos) {
            pos += marker.size();
            if (pos + 2 <= body.size() && body[pos] == '-' && body[pos + 1] == '-') break;
            if (pos + 2 <= body.size() && body[pos] == '\r' && body[pos + 1] == '\n') pos += 2;
            const auto header_end = body.find("\r\n\r\n", pos);
            if (header_end == std::string::npos) break;
            const std::string part_head = body.substr(pos, header_end - pos);
            const size_t data_start = header_end + 4;
            const auto next_marker = body.find("\r\n" + marker, data_start);
            if (next_marker == std::string::npos) break;
            const auto fn_pos = lower_ascii(part_head).find("filename=\"");
            if (fn_pos != std::string::npos) {
                const size_t fn_start = fn_pos + 10;
                const auto fn_end = part_head.find('"', fn_start);
                if (fn_end != std::string::npos) {
                    filename_out = part_head.substr(fn_start, fn_end - fn_start);
                    data_out = std::string_view(body.data() + data_start, next_marker - data_start);
                    return true;
                }
            }
            pos = next_marker + 2;
        }
        return false;
    }

    bool attend(Visit& v) {
        if (Clock::now() - v.came > patience) return true;
        if (v.answer.empty()) {
            char buffer[8192];
            for (;;) {
                const int n = ::recv(v.s, buffer, sizeof(buffer), 0);
                if (n == 0) {
                    if (!v.head_done) return true;
                    break;
                }
                if (n < 0) {
                    if (!contracts::platform::would_block()) return true;
                    return false;
                }
                if (!v.head_done) {
                    v.head.append(buffer, size_t(n));
                    const auto end = v.head.find("\r\n\r\n");
                    if (end != std::string::npos) {
                        v.body_in.assign(v.head.data() + end + 4, v.head.size() - (end + 4));
                        v.head.resize(end + 2);
                        v.head_done = true;
                        const std::string cl = header_value(v.head, "content-length");
                        if (!cl.empty()) {
                            const unsigned long long len = std::strtoull(cl.c_str(), nullptr, 10);
                            if (len > max_bytes_) {
                                say(v, "413 Payload Too Large", "application/json",
                                    std::make_shared<const std::string>("{\"error\":\"File exceeds configured max_bytes\"}"));
                                break;
                            }
                            v.expected_body = size_t(len);
                        }
                        if (v.body_in.size() >= v.expected_body) break;
                    } else if (v.head.size() > most_head) {
                        return true;
                    }
                } else {
                    if (v.body_in.size() + size_t(n) > max_bytes_) {
                        say(v, "413 Payload Too Large", "application/json",
                            std::make_shared<const std::string>("{\"error\":\"File exceeds configured max_bytes\"}"));
                        break;
                    }
                    v.body_in.append(buffer, size_t(n));
                    if (v.body_in.size() >= v.expected_body) break;
                }
            }
            if (v.answer.empty()) {
                if (!v.head_done || v.body_in.size() < v.expected_body) return false;
                reply(v);
            }
        }
        const size_t whole = v.answer.size() + (v.body_out ? v.body_out->size() : 0);
        for (size_t turn = 0; v.sent < whole && turn < most_a_turn;) {
            const bool head = v.sent < v.answer.size();
            const auto& from = head ? v.answer : *v.body_out;
            const size_t at = head ? v.sent : v.sent - v.answer.size();
            const int n = ::send(v.s, from.data() + at, int(std::min<size_t>(from.size() - at, 1u << 20)), link::platform::kSendFlags);
            if (n < 0 && contracts::platform::would_block()) return false;
            if (n <= 0) return true;
            v.sent += size_t(n);
            turn += size_t(n);
        }
        if (v.sent < whole) return false;
        ::shutdown(v.s, 1);
        char rest[256];
        const int n = ::recv(v.s, rest, sizeof(rest), 0);
        return n == 0 || (n < 0 && !contracts::platform::would_block());
    }

    static void say(Visit& v, const char* status, const char* kind, Bytes body) {
        v.answer = std::string("HTTP/1.1 ") + status +
                   "\r\nCache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n"
                   "Content-Type: " + std::string(kind) +
                   "\r\nContent-Length: " + std::to_string(body ? body->size() : 0) + "\r\n\r\n";
        v.body_out = std::move(body);
    }

    std::string build_form_html(const std::string& notice = {}) const {
        std::string html =
            "<!doctype html><html><head><meta charset=\"utf-8\"><title>" + html_escape(title_) + "</title>"
            "<style>body{font-family:monospace;max-width:46rem;margin:2rem auto;padding:1rem;background:#111;color:#d8e6d4}"
            "fieldset{border:1px solid #4a6;padding:1rem}button{padding:.4rem 1rem;font-family:monospace}</style></head><body>"
            "<h1>" + html_escape(title_) + "</h1>"
            "<p>Configured inbox: <code>" + html_escape(inbox_utf8_) + "</code></p>"
            "<p>Accepted files: <strong>" + std::to_string(accepted_) + "</strong>" +
            (last_file_.empty() ? std::string() : " | Last arrival: <code>" + html_escape(last_file_) + "</code>") + "</p>";
        if (!notice.empty()) html += "<p><strong>" + html_escape(notice) + "</strong></p>";
        html +=
            "<form method=\"POST\" action=\"/upload\" enctype=\"multipart/form-data\">"
            "<fieldset><legend>Submit image to NN inference rack</legend>"
            "<input type=\"file\" name=\"file\" accept=\"image/*,.png,.bmp,.jpg,.jpeg\" required> "
            "<button type=\"submit\">Upload</button>"
            "</fieldset></form>"
            "<p><a href=\"/status\" style=\"color:#8d8\">/status</a></p></body></html>\n";
        return html;
    }

    std::string build_status_json() const {
        return "{\"port\":" + std::to_string(port_) +
               ",\"inbox\":\"" + json_escape(inbox_utf8_) +
               "\",\"accepted\":" + std::to_string(accepted_) +
               ",\"last_file\":\"" + json_escape(last_file_) + "\"}\n";
    }

    void reply(Visit& v) {
        const auto text = [](std::string s) { return std::make_shared<const std::string>(std::move(s)); };
        const auto first = v.head.substr(0, v.head.find("\r\n"));
        const auto sp1 = first.find(' ');
        const auto sp2 = sp1 == std::string::npos ? std::string::npos : first.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) {
            return say(v, "400 Bad Request", "application/json", text("{\"error\":\"Malformed request line\"}"));
        }
        const std::string method = first.substr(0, sp1);
        std::string target = first.substr(sp1 + 1, sp2 - sp1 - 1);
        if (const auto q = target.find('?'); q != std::string::npos) target.resize(q);

        if (method == "GET" && (target == "/" || target == "/upload")) {
            return say(v, "200 OK", "text/html; charset=utf-8", text(build_form_html()));
        }
        if (method == "GET" && target == "/status") {
            return say(v, "200 OK", "application/json", text(build_status_json()));
        }
        if (method == "POST" && target == "/upload") {
            const std::string ct = header_value(v.head, "content-type");
            std::string raw_name = header_value(v.head, "x-filename");
            std::string_view payload(v.body_in.data(), v.body_in.size());
            if (lower_ascii(ct).find("multipart/form-data") != std::string::npos) {
                if (!extract_multipart_file(ct, v.body_in, raw_name, payload)) {
                    return say(v, "400 Bad Request", "application/json",
                               text("{\"error\":\"No multipart file field found\"}"));
                }
            }
            if (payload.empty()) {
                return say(v, "400 Bad Request", "application/json", text("{\"error\":\"Empty file upload\"}"));
            }
            std::error_code ec;
            fs::create_directories(inbox_, ec);
            if (ec) {
                return say(v, "500 Internal Server Error", "application/json",
                           text("{\"error\":\"Cannot open configured inbox directory\"}"));
            }
            const uint64_t seq = accepted_ + 1;
            char prefix[32];
            std::snprintf(prefix, sizeof(prefix), "%06llu_", (unsigned long long)seq);
            const std::string safe_name = std::string(prefix) + sanitize_filename(raw_name);
            const fs::path staging = inbox_ / path_of_utf8("." + safe_name + ".tmp");
            const fs::path final_path = inbox_ / path_of_utf8(safe_name);
            {
                std::ofstream out(staging, std::ios::binary | std::ios::trunc);
                if (!out.write(payload.data(), std::streamsize(payload.size())) || !out.good()) {
                    fs::remove(staging, ec);
                    return say(v, "500 Internal Server Error", "application/json",
                               text("{\"error\":\"Failed writing staged upload\"}"));
                }
            }
            fs::rename(staging, final_path, ec);
            if (ec) {
                fs::remove(staging, ec);
                return say(v, "500 Internal Server Error", "application/json",
                           text("{\"error\":\"Failed publishing staged upload\"}"));
            }
            accepted_ = seq;
            last_file_ = safe_name;
            pending_arrivals_.push_back(safe_name);
            const std::string accept_hdr = lower_ascii(header_value(v.head, "accept"));
            if (accept_hdr.find("application/json") != std::string::npos) {
                return say(v, "201 Created", "application/json",
                           text("{\"ok\":true,\"file\":\"" + json_escape(safe_name) +
                                "\",\"bytes\":" + std::to_string(payload.size()) +
                                ",\"inbox\":\"" + json_escape(inbox_utf8_) + "\"}\n"));
            }
            return say(v, "201 Created", "text/html; charset=utf-8",
                       text(build_form_html("Accepted " + safe_name + " (" + std::to_string(payload.size()) + " bytes)")));
        }
        say(v, "404 Not Found", "application/json", text("{\"error\":\"Not here\"}"));
    }
};

}  // namespace nodus::net

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::net::HttpUploadPageTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }
