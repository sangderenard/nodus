#include "nodus_headless_abi.h"
#include "turing_regex.h"
#include <cstring>
#include <memory>

static_assert(sizeof(NodusRegexRequest) == 64 && sizeof(NodusRegexSpan) == 16);

extern "C" NODUS_HEADLESS_API int32_t nodus_regex_request(
    void* packet, uint64_t bytes, uint32_t default_action, uint32_t default_flags) {
    NodusRegexRequest r{};
    if (!packet || bytes < sizeof(r) || bytes > SIZE_MAX) return 0;
    std::memcpy(&r, packet, sizeof(r));
    const uint64_t begin = sizeof(r) + uint64_t(r.pattern_bytes) + r.subject_bytes;
    const uint64_t stride = uint64_t(r.capture_slots) * sizeof(NodusRegexSpan);
    if (r.version != 1 || !stride || begin > bytes || r.capacity > (bytes - begin) / stride ||
        r.next_byte > r.subject_bytes || r.retry_nonempty > 1) return 0;
    auto* pattern = static_cast<uint8_t*>(packet) + sizeof(r);
    auto* subject = pattern + r.pattern_bytes;
    auto* records = subject + r.subject_bytes;
    // Pin the effective defaults across continuation pages. A new request
    // starts with status DONE and may omit either override independently.
    if (r.status != NODUS_RE_MORE) {
        r.effective_action = r.action == NODUS_RE_DEFAULT ? default_action : r.action;
        r.effective_flags = r.flags == NODUS_RE_DEFAULT_FLAGS ? default_flags : r.flags;
    }
    r.used = r.groups = r.error_byte = 0;
    r.error_code = 0;
    const auto finish = [&](uint32_t status) {
        r.status = status;
        std::memcpy(packet, &r, sizeof(r));
        return 1;
    };
    uint32_t options = 0;
    if (r.effective_action < NODUS_RE_SEARCH || r.effective_action > NODUS_RE_FINDITER ||
        !turing_regex_options(r.effective_flags, &options)) return finish(NODUS_RE_BAD_OPTIONS);
    PCRE2_SIZE offset = 0;
    int error = 0;
    std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)> code(
        pcre2_compile(pattern, r.pattern_bytes, options, &error, &offset, nullptr), pcre2_code_free);
    if (!code) {
        r.error_code = error;
        r.error_byte = static_cast<uint32_t>(offset);
        return finish(NODUS_RE_BAD_PATTERN);
    }
    pcre2_pattern_info(code.get(), PCRE2_INFO_CAPTURECOUNT, &r.groups);
    if (r.capture_slots <= r.groups) return finish(NODUS_RE_SHORT_RECORD);
    std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data(
        pcre2_match_data_create_from_pattern(code.get(), nullptr), pcre2_match_data_free);
    if (!data) {
        r.error_code = PCRE2_ERROR_NOMEMORY;
        return finish(NODUS_RE_MATCH_ERROR);
    }
    offset = r.next_byte;
    uint32_t mode = r.retry_nonempty ? PCRE2_NOTEMPTY_ATSTART : 0;
    if (r.effective_action == NODUS_RE_MATCH) mode |= PCRE2_ANCHORED;
    if (r.effective_action == NODUS_RE_FULLMATCH) mode |= PCRE2_ANCHORED | PCRE2_ENDANCHORED;
    for (;;) {
        const int rc = pcre2_match(code.get(), subject, r.subject_bytes, offset, mode, data.get(), nullptr);
        if (rc == PCRE2_ERROR_NOMATCH) return finish(NODUS_RE_DONE);
        if (rc < 0) {
            r.error_code = rc;
            return finish(NODUS_RE_MATCH_ERROR);
        }
        // One lookahead distinguishes an exactly full response from overflow.
        // The unreported match is retried from the same cursor on the next page.
        if (r.used == r.capacity) return finish(NODUS_RE_MORE);
        const auto* spans = pcre2_get_ovector_pointer(data.get());
        auto* record = records + stride * r.used;
        for (uint32_t g = 0; g < r.capture_slots; ++g) {
            NodusRegexSpan span{UINT64_MAX, UINT64_MAX};
            if (g < static_cast<uint32_t>(rc) && spans[2*g] != PCRE2_UNSET)
                span = {spans[2*g], spans[2*g+1]};
            std::memcpy(record + sizeof(span)*g, &span, sizeof(span));
        }
        ++r.used;
        if (r.effective_action != NODUS_RE_FINDITER ||
            !pcre2_next_match(data.get(), &offset, &mode)) return finish(NODUS_RE_DONE);
        r.next_byte = static_cast<uint32_t>(offset);
        r.retry_nonempty = (mode & PCRE2_NOTEMPTY_ATSTART) != 0;
    }
}
