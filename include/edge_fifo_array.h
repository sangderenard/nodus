// edge_fifo_array.h -- a table's edge FIFOs, each held by reference so two tables may hold the same one.
//
// A FIFO is a ring with one writer and its readers; nothing in it cares which canvas either end stands in. A table
// keeps one FIFO per edge, indexed as its edges are; share() makes an edge of this table hold another table's FIFO,
// so a cable from a table in one canvas to a table in another, however they are nested, is one FIFO (owner,
// 2026-12-16: "there's no inherent principle that says the fifo lines have to care about the nesting structure").
#pragma once

#include "edge_tensor_fifo.h"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

extern "C++" {
class EdgeFifoArray {
    using Slots = std::vector<std::shared_ptr<EdgeTensorFifo>>;

public:
    template <class It, class Ref>
    struct Iter {
        It at;
        Ref operator*() const { return **at; }
        Iter& operator++() { ++at; return *this; }
        Iter operator+(std::ptrdiff_t n) const { return {at + n}; }
        bool operator!=(const Iter& o) const { return at != o.at; }
        bool operator==(const Iter& o) const { return at == o.at; }
    };
    using iterator = Iter<Slots::iterator, EdgeTensorFifo&>;
    using const_iterator = Iter<Slots::const_iterator, const EdgeTensorFifo&>;

    EdgeTensorFifo& operator[](std::size_t i) { return *slots_[i]; }
    const EdgeTensorFifo& operator[](std::size_t i) const { return *slots_[i]; }
    std::size_t size() const { return slots_.size(); }
    bool empty() const { return slots_.empty(); }
    void clear() { slots_.clear(); }
    void push_back(EdgeTensorFifo&& fifo) { slots_.push_back(std::make_shared<EdgeTensorFifo>(std::move(fifo))); }
    void resize(std::size_t n) {
        if (n < slots_.size()) { slots_.resize(n); return; }
        while (slots_.size() < n) slots_.push_back(std::make_shared<EdgeTensorFifo>());
    }
    iterator begin() { return {slots_.begin()}; }
    iterator end() { return {slots_.end()}; }
    const_iterator begin() const { return {slots_.cbegin()}; }
    const_iterator end() const { return {slots_.cend()}; }
    void erase(iterator it) { slots_.erase(it.at); }

    // The FIFO object of edge i, to share with another table.
    const std::shared_ptr<EdgeTensorFifo>& held(std::size_t i) const { return slots_[i]; }
    // Edge i of this table holds `fifo` from now on (its own is let go).
    void share(std::size_t i, std::shared_ptr<EdgeTensorFifo> fifo) { slots_[i] = std::move(fifo); }

private:
    Slots slots_;
};
}  // extern "C++"
