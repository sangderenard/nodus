#pragma once
#include <stdint.h>

// One exclusively lent, writable U8 tensor. The header is followed by the
// pattern, subject (UTF-8, no terminators), then capacity records. All
// offsets are bytes. The row does not retain the tensor or any pointer.
// A record is capture_slots consecutive NodusRegexSpan values. Slot 0 is
// the entire match. Slots 1..groups are numbered captures, including named
// captures in PCRE2 order. Unset is {UINT64_MAX,UINT64_MAX}, empty is {i,i}.
enum NodusRegexAction {
    NODUS_RE_DEFAULT = 0, NODUS_RE_SEARCH = 1, NODUS_RE_MATCH = 2,
    NODUS_RE_FULLMATCH = 3, NODUS_RE_FINDITER = 4
};
enum NodusRegexFlags {
    NODUS_RE_IGNORECASE = 2, NODUS_RE_MULTILINE = 8, NODUS_RE_DOTALL = 16,
    NODUS_RE_UNICODE = 32, NODUS_RE_VERBOSE = 64, NODUS_RE_ASCII = 256
};
#define NODUS_RE_DEFAULT_FLAGS UINT32_MAX
enum NodusRegexStatus {
    NODUS_RE_DONE = 0, NODUS_RE_MORE = 1, NODUS_RE_SHORT_RECORD = 2,
    NODUS_RE_BAD_PATTERN = 3, NODUS_RE_MATCH_ERROR = 4, NODUS_RE_BAD_OPTIONS = 5
};
typedef struct NodusRegexSpan { uint64_t start, end; } NodusRegexSpan;
typedef struct NodusRegexRequest {
    uint32_t version;                  // 1
    uint32_t action, flags;            // explicit fields override the row defaults
    uint32_t capacity, capture_slots;   // caller's record count and width
    uint32_t pattern_bytes, subject_bytes;
    uint32_t next_byte, retry_nonempty; // initially zero; preserved for MORE
    uint32_t used, status, groups;       // groups excludes the whole match
    int32_t error_code;                // PCRE2 code for a pattern or match error
    uint32_t error_byte, effective_action, effective_flags;
} NodusRegexRequest;
