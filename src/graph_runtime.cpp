#include "graph_runtime.h"

#include <atomic>

namespace {
std::atomic<uint64_t> g_runtimes_live{0}, g_runtimes_made{0};
}
uint64_t nodus_graph_runtimes_live() { return g_runtimes_live.load(std::memory_order_relaxed); }
uint64_t nodus_graph_runtimes_made() { return g_runtimes_made.load(std::memory_order_relaxed); }

GraphRuntime::GraphRuntime() {
    thread_mgr = std::make_unique<ThreadManager>();
    thread_mgr->set_graph_runtime(this);
    g_runtimes_live.fetch_add(1, std::memory_order_relaxed);
    g_runtimes_made.fetch_add(1, std::memory_order_relaxed);
}

GraphRuntime::~GraphRuntime() { g_runtimes_live.fetch_sub(1, std::memory_order_relaxed); }
