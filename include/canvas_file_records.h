#pragma once
// A canvas file is lines of text, with one exception: ROW_STATE_BYTES <module> <row> <n> is followed by exactly n raw
// bytes and a newline -- a row's own saved state (ITool::serialize). A canvas row's state is the canvas it holds, so
// nested canvases sit inside their holder byte for byte; the older ROW_STATE record carried them as hex, doubling the
// size at each depth of nesting. A canvas file is opened binary to be read, and every reader that walks its lines
// passes each line through next_canvas_line, which strips a '\r' and steps over a record's raw bytes.
#include <istream>
#include <sstream>
#include <string>

namespace nodus::canvas_file {

inline constexpr char kRowStateBytes[] = "ROW_STATE_BYTES";

// The size a ROW_STATE_BYTES line announces, or -1 when the line is not one.
inline long long row_state_bytes_size(const std::string& line) {
    if (line.rfind("ROW_STATE_BYTES ", 0) != 0) return -1;
    std::istringstream ss(line.substr(sizeof(kRowStateBytes)));
    long long module = 0, row = 0, n = -1;
    if (!(ss >> module >> row >> n) || n < 0) return -1;
    return n;
}

// The next line of a canvas file for a reader that does not want row states: a ROW_STATE_BYTES record's raw bytes are
// skipped (its line is still returned). False at the end of the file.
inline bool next_canvas_line(std::istream& in, std::string& line) {
    if (!std::getline(in, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (const long long n = row_state_bytes_size(line); n >= 0) {
        in.ignore(static_cast<std::streamsize>(n));
        in.ignore(1);   // the newline after the bytes
    }
    return true;
}

}  // namespace nodus::canvas_file
