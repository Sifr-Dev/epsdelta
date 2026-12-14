#pragma once

#ifndef EPSDELTA_HAVE_TLX
#define EPSDELTA_HAVE_TLX 0
#endif

#include "index.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#if EPSDELTA_HAVE_TLX
#include "tlx/container/btree_multiset.hpp"
#endif

namespace epsdelta {

// Wrapper around TLX's B+ tree (tlx/container/btree_multiset.hpp, pinned
// v0.6.1). We use btree_multiset rather than btree_set so duplicate keys keep
// their ranks: a set would silently collapse duplicates and its lower_bound
// rank would no longer match std::lower_bound on the input array.
//
// Rank translation problem: TLX iterators expose only (leaf, slot) -- there
// is no O(log n) rank/distance operation, and std::distance(begin, it) is a
// linear leaf walk. Returning an iterator's rank is however the IIndex
// contract, so build() additionally snapshots one sampled key per block of
// kBlockSize consecutive keys (the "rank table"). lower_bound() then:
//   1. it = tree.lower_bound(key)                    (genuine B+ tree search)
//   2. succ = *it; locate succ's block via the sampled keys (binary search)
//   3. walk *backwards* from it to the block's first key (at most kBlockSize
//      steps) -- that key's first occurrence is exactly the block start
//      whenever the block boundary is not a duplicate boundary.
// If the block boundary falls inside a duplicate run, step 3 would start
// before the block, so we fall back to the exact (linear) std::distance.
// Duplicate-heavy inputs are handled correctly; unique sorted benchmark
// data (SOSD) never takes the fallback. All rank-table memory is charged to
// this index's size_bytes().
//
// Footprint estimate: TLX exposes get_stats() (leaf/inner-node counts) but
// no byte size. estimated_tree_bytes() mirrors the pinned upstream node
// layouts with the public slot-count constants (leaf_slotmax/inner_slotmax):
//   leaf  ~= padded node header + prev/next leaf pointers
//            + leaf_slotmax * sizeof(key)
//   inner ~= padded node header + inner_slotmax * sizeof(key)
//            + (inner_slotmax+1) * sizeof(void*)
// This is a documented lower-bound estimate: per-node allocator metadata and
// malloc rounding are excluded (nodes are individually heap-allocated).
// total_bytes() = estimated tree bytes + rank-table bytes;
// data_bytes()  = logical key payload n*sizeof(uint64_t) (the tree itself is
// the primary storage -- no separate sorted array is kept);
// size_bytes()  = total_bytes() - data_bytes() (index-only overhead).
class TlxBTreeWrapper final : public IIndex {
public:
    static constexpr std::size_t kBlockSize = 32;

    TlxBTreeWrapper() = default;

    void build(const std::vector<std::uint64_t>& data) override {
#if EPSDELTA_HAVE_TLX
        tree_.clear();
        block_firsts_.clear();
        block_boundary_dup_.clear();
        n_ = data.size();
        if (!data.empty()) {
            tree_.bulk_load(data.begin(), data.end());
        }
        // Snapshot sampled keys (and duplicate-boundary flags) in one pass.
        std::uint64_t prev_key = 0;
        std::size_t rank = 0;
        for (auto it = tree_.begin(); it != tree_.end(); ++it, ++rank) {
            if (rank % kBlockSize == 0) {
                block_firsts_.push_back(*it);
                block_boundary_dup_.push_back(rank > 0 && *it == prev_key);
            }
            prev_key = *it;
        }
#else
        (void)data;
        throw std::runtime_error("TlxBTreeWrapper: build attempted but TLX "
                                 "was not fetched (EPSDELTA_HAVE_TLX=0)");
#endif
    }

    std::size_t lower_bound(std::uint64_t key) const override {
#if EPSDELTA_HAVE_TLX
        if (n_ == 0) {
            return 0;
        }
        auto it = tree_.lower_bound(key);
        if (it == tree_.end()) {
            return n_;
        }
        const std::uint64_t succ = *it;
        std::size_t idx = static_cast<std::size_t>(
                              std::upper_bound(block_firsts_.begin(), block_firsts_.end(), succ) -
                              block_firsts_.begin());
        if (idx == 0) {
            idx = 1; // succ >= first sampled key always; defensive only
        }
        --idx;
        if (block_boundary_dup_[idx]) {
            return rank_by_distance(it);
        }
        // Walk back over the contiguous run of elements >= this block's
        // first key. With a duplicate-clean boundary that run starts exactly
        // at the block start (rank idx*kBlockSize), even if the first key
        // itself repeats inside the block.
        auto cur = it;
        std::size_t steps = 0;
        while (cur != tree_.begin()) {
            auto prev = cur;
            --prev;
            if (*prev < block_firsts_[idx]) {
                break;
            }
            cur = prev;
            ++steps;
            if (steps > kBlockSize) {
                return rank_by_distance(it);
            }
        }
        return idx * kBlockSize + steps;
#else
        (void)key;
        throw std::runtime_error("TlxBTreeWrapper: TLX not available");
#endif
    }

    std::size_t size_bytes() const override {
#if EPSDELTA_HAVE_TLX
        const std::size_t total = total_bytes();
        const std::size_t payload = data_bytes();
        return total > payload ? total - payload : total;
#else
        return 0;
#endif
    }
    std::size_t data_bytes() const override { return n_ * sizeof(std::uint64_t); }
    std::size_t element_count() const override { return n_; }
    std::string name() const override { return "TlxBTree"; }

    std::size_t total_bytes() const override {
#if EPSDELTA_HAVE_TLX
        return estimated_tree_bytes() + snapshot_bytes();
#else
        return 0;
#endif
    }

    // Accessors for reporting / case studies.
    std::size_t leaf_count() const {
#if EPSDELTA_HAVE_TLX
        return static_cast<std::size_t>(tree_.get_stats().leaves);
#else
        return 0;
#endif
    }
    std::size_t inner_node_count() const {
#if EPSDELTA_HAVE_TLX
        return static_cast<std::size_t>(tree_.get_stats().inner_nodes);
#else
        return 0;
#endif
    }
    std::size_t snapshot_bytes() const {
        return block_firsts_.capacity() * sizeof(std::uint64_t) +
               block_boundary_dup_.capacity() * sizeof(char);
    }
    std::size_t estimated_tree_bytes() const {
#if EPSDELTA_HAVE_TLX
        const auto stats = tree_.get_stats();
        return static_cast<std::size_t>(stats.leaves) * leaf_node_bytes() +
               static_cast<std::size_t>(stats.inner_nodes) * inner_node_bytes();
#else
        return 0;
#endif
    }

private:
#if EPSDELTA_HAVE_TLX
    using Tree = tlx::btree_multiset<std::uint64_t>;

    std::size_t rank_by_distance(const typename Tree::const_iterator& it) const {
        return static_cast<std::size_t>(std::distance(tree_.begin(), it));
    }

    static constexpr std::size_t align_up(std::size_t v, std::size_t a) {
        return ((v + a - 1) / a) * a;
    }
    // Mirrors upstream node structs (node header = 2 x unsigned short).
    static constexpr std::size_t node_header_bytes() {
        return align_up(2 * sizeof(unsigned short), sizeof(void*));
    }
    static constexpr std::size_t leaf_node_bytes() {
        return node_header_bytes() + 2 * sizeof(void*) +
               static_cast<std::size_t>(Tree::leaf_slotmax) * sizeof(std::uint64_t);
    }
    static constexpr std::size_t inner_node_bytes() {
        return node_header_bytes() +
               static_cast<std::size_t>(Tree::inner_slotmax) * sizeof(std::uint64_t) +
               (static_cast<std::size_t>(Tree::inner_slotmax) + 1) * sizeof(void*);
    }

    Tree tree_;
#endif
    std::vector<std::uint64_t> block_firsts_;
    std::vector<char> block_boundary_dup_;
    std::size_t n_ = 0;
};

} // namespace epsdelta
