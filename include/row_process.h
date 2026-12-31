#pragma once
// A row run in a process of its own, optional like its guard (row_guard.h). The table holds a stand-in with the row's
// interface; the row itself runs in nodus_row_host. Every other row is untouched: the stand-in is only another instance.
//
// The two talk over one block of shared memory, one side at a time. A run carries the stack over and back; the row's
// port calls come back to the house as they are made. A tensor is copied straight between the two processes when it is
// handed over: a mint's handle keeps one copy in the row's process, filled again each time it arrives, and dropped when
// the house's own is gone. A row that destroys a handle destroys the house's too.
//
// The fields its table's rows share (table_object.h) go over with each run and come back when it has done.
//
// So the row can crash, spoil its memory or never return (kRunLimitMs) and only its table stops. It costs two handovers
// a run, two more a port call, and a copy a tensor. A row that writes into a tensor it handed on in an earlier run is
// not seen to; one that shares a graphics context, the tool registry or the graph itself is refused by why_not_apart.
#include "tool_api.h"

#include <functional>
#include <memory>
#include <string>

namespace nodus {

inline constexpr unsigned kRunLimitMs = 5000, kStartLimitMs = 30000;
inline constexpr size_t kMostFields = size_t(4) << 20;   // bytes of shared fields a run can carry

class RowProcess;
using RowInstance = std::unique_ptr<ITool, std::function<void(ITool*)>>;

// Empty when this row may run apart, else why not. `library` must be loaded here; `object_bytes`: the size of its table's shared fields.
std::string why_not_apart(ITool& row, const std::string& library, size_t object_bytes);
// The same for a row whose program is to end when no packet comes: not one that something else than a packet speaks to.
std::string why_not_asleep(ITool& row, const std::string& library, size_t object_bytes);
// A process with the library loaded and one row made from it; null with `why`. Takes a while, and touches no graph.
std::shared_ptr<RowProcess> start_row_process(const std::string& library, std::string& why);
// The stand-in for that process's row, to be initialised and given its state like any other.
RowInstance row_apart(std::shared_ptr<RowProcess> process);
bool is_row_apart(const ITool* row);
// nodus_row_host's main.
int row_host_main(int argc, char** argv);

}  // namespace nodus
