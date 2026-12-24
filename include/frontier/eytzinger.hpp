#pragma once

#include "index.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace epsdelta {

// Binary search over the sorted keys laid out in Eytzinger (breadth-first)
// order, the classic "Khuong-Morin" implicit tree.
//
// Layout (1-indexed, node k has children 2k and 2k+1, slot 0 unused):
//  - build() fills slot k by an in-order walk of the implicit tree over
//    positions 0..n-1, so the in-order sequence of slots is exactly the
//    sorted array. Slots are never padded: the array has n+1 entries and
//    every slot 1..n holds one key.
//  - rank_[k] records the sorted position of the key stored in slot k. It
//    is what turns the descent into a lower_bound *position*: a step that
//    goes right at slot k proves every rank <= rank_[k] is below the query,
//    so lo = rank_[k] + 1; a step that goes left keeps lo.
//
// lower_bound(key) = std::lower_bound(data.begin(), data.end(), key) - begin
// for every input, including duplicates and keys above the maximum.
//
// Memory accounting (IIndex contract):
//  - data_bytes(): n * 8, the primary key payload (the layout holds the
//    same n keys, no padding).
//  - size_bytes(): the rank table (n * 4) plus vector bookkeeping; the
//    Eytzinger layout itself adds no bytes beyond the key payload, unlike
//    padded layouts which are charged their slack here.
class EytzingerIndex final : public IIndex {
public:
    EytzingerIndex() = default;
    explicit EytzingerIndex(const std::vector<std::uint64_t>& data) { build(data); }

    void build(const std::vector<std::uint64_t>& data) override {
        n_ = data.size();
        layout_.assign(n_ + 1, 0);
        rank_.assign(n_ + 1, 0);
        std::size_t cursor = 0;
        fill_subtree(1, cursor, data);
    }

    std::size_t lower_bound(std::uint64_t key) const override {
        std::size_t k = 1;
        std::size_t lo = 0;
        while (k <= n_) {
            __builtin_prefetch(&layout_[2 * k], 0, 3);
            if (layout_[k] < key) {
                lo = static_cast<std::size_t>(rank_[k]) + 1;
                k = 2 * k + 1;
            } else {
                k = 2 * k;
            }
        }
        return lo;
    }

    std::size_t size_bytes() const override {
        return rank_.size() * sizeof(std::uint32_t) + 2 * sizeof(std::vector<std::uint64_t>) +
               4 * sizeof(std::size_t);
    }
    std::size_t data_bytes() const override { return n_ * sizeof(std::uint64_t); }
    std::size_t element_count() const override { return n_; }
    std::string name() const override { return "Eytzinger"; }

    // Views for the explicit k-way state machine (see frontier/stepper.hpp).
    const std::uint64_t* layout_data() const { return layout_.data(); }
    const std::uint32_t* rank_data() const { return rank_.data(); }
    std::size_t count() const { return n_; }

private:
    void fill_subtree(std::size_t slot, std::size_t& cursor,
                      const std::vector<std::uint64_t>& data) {
        if (slot > n_) {
            return;
        }
        fill_subtree(2 * slot, cursor, data);
        layout_[slot] = data[cursor];
        rank_[slot] = static_cast<std::uint32_t>(cursor);
        ++cursor;
        fill_subtree(2 * slot + 1, cursor, data);
    }

    std::vector<std::uint64_t> layout_; // 1-indexed BFS slots, size n+1
    std::vector<std::uint32_t> rank_;   // sorted position of each slot's key
    std::size_t n_ = 0;
};

} // namespace epsdelta
