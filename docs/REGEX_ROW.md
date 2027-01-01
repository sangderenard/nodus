# Native `re` row

The caller lends one writable, contiguous, rank-one U8 tensor. The same
handle stays on top of the stack. Give the row exclusive access to the
buffer. It rejects a second copy of the handle on the same stack. Aliases
in other frames and tables are the caller's responsibility. The row holds
no tensor or pattern after execution.

## Wiring

The stack holds one complete request. Use lossless transport for requests.
The row's two optional input ports, `action` and `flags`, each take one
uint32. Configure each control edge with **one slot and top_k = 1** so a
new write replaces an unread setting. The row samples both once per
execution and keeps each last setting independently. The initial settings
are FINDITER and zero. Explicit settings in the request take precedence.
Use them when an action or flags must travel with a particular subject.

## Request and response

Use [regex_request.h](../include/regex_request.h) and native byte order.
Zero-initialize a version 1 header, set `flags = NODUS_RE_DEFAULT_FLAGS`
for the port value, and supply lengths, capacity and capture_slots.
The exact minimum size is

    64 + pattern_bytes + subject_bytes + capacity * capture_slots * 16

Append the pattern and subject as UTF-8 bytes without terminators, then
reserve that many record bytes. Records need no alignment. Read them with
memcpy. Each contains the whole match and all numbered captures, including
named groups. Offsets are half-open **bytes** into the retained subject.
Empty captures have equal endpoints. Both endpoints are UINT64_MAX for an
unmatched group. For example, matching `(a)?(b*)c` against `c` yields
`[0,1)`, unset, and `[0,0)`.

Read only the first `used` records. For MORE, consume them and submit the
same tensor again. The cursor and settings are preserved, including after
an empty match. Zero capacity can report MORE but needs space to progress.
SHORT_RECORD reports the required `groups + 1` slots. Invalid options,
patterns and match failures have separate statuses. A malformed envelope
refuses the row with the original tensor unchanged. Start each new request
with a fresh zeroed header.

PCRE2 is the pattern dialect. SEARCH, MATCH, FULLMATCH and FINDITER support
the flag subset in the header. PCRE2 and Python can differ on Unicode,
syntax and matching behavior. Match text is never sent through CPython.

## Build and test

Set the CMake cache path `NODUS_TURING_ROOT` to the Turing checkout with
`src/compiler/native_regex` (default sibling `../turing`). The headless
library and native host link its vendored PCRE2 statically. Redistribute
Turing's `src/compiler/vendor/pcre2/LICENCE.md` with the binaries.
The `re` and `regex_row_test` targets require that checkout. The test
uses the tool factory, actual FIFO, stack and tensor provider directly.
It needs no canvas, service connection or running instance.
