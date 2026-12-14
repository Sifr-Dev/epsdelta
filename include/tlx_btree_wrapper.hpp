#pragma once

#ifndef EPSDELTA_HAVE_TLX
#define EPSDELTA_HAVE_TLX 0
#endif

#include "index.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if EPSDELTA_HAVE_TLX
#include "tlx/container/btree_map.hpp"
#endif

namespace epsdelta {

// Wrapper around TLX's B+ tree (tlx/container/btree_map.hpp, pinned
// v0.6.1) storing one (key, rank) pair per DISTINCT key in the input.
//
// Why btree_map with dedup, not btree_multimap: btree_multimap does exist
// in the pinned TLX and its bulk_load() copies the input range into leaves
// sequentially, so in this build ranks of equal keys would in fact stay in
// input order. But TLX itself does not guarantee that ordering for
// duplicate keys (btree_multimap.hpp, operator== comment: "Beware of the
// random ordering of duplicate keys"), and correctness on duplicate-heavy
// inputs (all-same keys, long duplicate runs) is mandatory here. Keeping
// only the FIRST rank per key in a btree_map is exact by construction --
// lower_bound() never depends on TLX's ordering of equal keys -- and it
// also stores strictly less for duplicate-heavy inputs. The pair vector
// used for bulk_load is transient build scratch, freed by build().
//
// Rank translation is O(1) after the tree search: build() bulk-loads the
// deduped (key, first_rank) pairs sorted by key (input is sorted
// non-decreasing, so first occurrences appear in key order), and
// lower_bound() is
//   it = tree.lower_bound(key); return it == end ? n : it->second;
// Correctness for missing keys: the successor distinct key's stored rank
// is its first occurrence in the original input, which is exactly
// std::lower_bound's answer. For a present key the unique stored pair
// holds its first occurrence rank. Empty input returns 0; there is no
// sentinel key, so UINT64_MAX keys/queries need no special casing.
//
// Memory accounting (honest; TLX exposes get_stats() leaf/inner counts
// but no byte size, so estimated_tree_bytes() mirrors the pinned upstream
// node layouts with the public slot-count constants):
//   leaf_node_bytes  ~= padded node header (2 x unsigned short aligned to
//                       pointer alignment) + prev/next leaf pointers
//                       + leaf_slotmax * sizeof(pair<uint64_t,uint64_t>)
//   inner_node_bytes ~= padded node header
//                       + inner_slotmax * sizeof(uint64_t)   (slot keys)
//                       + (inner_slotmax+1) * sizeof(void*)  (children)
//   total_bytes()    = estimated_tree_bytes()
//                    = leaves * leaf_node_bytes
//                      + inner_nodes * inner_node_bytes   (via get_stats())
//                    i.e. the full estimated node footprint: stored keys,
//                    stored ranks, child/leaf pointers and the unused
//                    slack inside partially filled nodes. Per-node
//                    allocator metadata / malloc rounding are excluded
//                    (documented lower-bound estimate; nodes are
//                    individually heap-allocated).
//   data_bytes()     = n_unique * sizeof(uint64_t)
//                    the primary key payload concept: one 8-byte key per
//                    distinct key stored in the leaves.
//   size_bytes()     = total_bytes() - data_bytes()
//                    index-only overhead beyond the key payload. This
//                    therefore INCLUDES the stored rank values
//                    (n_unique * sizeof(uint64_t)) in addition to node
//                    headers, pointers and slack: ranks are charged to
//                    index overhead, not to the key payload.
//   element_count()  = n, the original input size (including duplicates).
class TlxBTreeWrapper final : public IIndex {
public:
    TlxBTreeWrapper() = default;

    void build(const std::vector<std::uint64_t>& data) override {
#if EPSDELTA_HAVE_TLX
        tree_.clear();
        n_ = data.size();
        n_unique_ = 0;
        for (std::size_t i = 0; i < data.size(); ++i) {
            if (i == 0 || data[i] != data[i - 1]) {
                ++n_unique_;
            }
        }
        if (n_unique_ > 0) {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
            pairs.reserve(n_unique_);
            for (std::size_t i = 0; i < data.size(); ++i) {
                if (i == 0 || data[i] != data[i - 1]) {
                    pairs.emplace_back(data[i], static_cast<std::uint64_t>(i));
                }
            }
            tree_.bulk_load(pairs.begin(), pairs.end());
        }
#else
        (void)data;
        throw std::runtime_error("TlxBTreeWrapper: build attempted but TLX "
                                 "was not fetched (EPSDELTA_HAVE_TLX=0)");
#endif
    }

    std::size_t lower_bound(std::uint64_t key) const override {
#if EPSDELTA_HAVE_TLX
        auto it = tree_.lower_bound(key);
        return it == tree_.end() ? n_ : static_cast<std::size_t>(it->second);
#else
        (void)key;
        throw std::runtime_error("TlxBTreeWrapper: TLX not available");
#endif
    }

    std::size_t size_bytes() const override {
#if EPSDELTA_HAVE_TLX
        const std::size_t total = total_bytes();
        const std::size_t payload = data_bytes();
        return total > payload ? total - payload : 0;
#else
        return 0;
#endif
    }
    // One 8-byte key per distinct key (see header comment).
    std::size_t data_bytes() const override {
        return n_unique_ * sizeof(std::uint64_t);
    }
    std::size_t element_count() const override { return n_; }
    std::string name() const override { return "tlx_btree"; }

    std::size_t total_bytes() const override {
#if EPSDELTA_HAVE_TLX
        return estimated_tree_bytes();
#else
        return 0;
#endif
    }

    // Accessors for reporting / case studies.
    std::size_t unique_count() const { return n_unique_; }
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
    using Tree = tlx::btree_map<std::uint64_t, std::uint64_t>;

    static constexpr std::size_t align_up(std::size_t v, std::size_t a) {
        return ((v + a - 1) / a) * a;
    }
    // Mirrors upstream node structs (node header = 2 x unsigned short).
    static constexpr std::size_t node_header_bytes() {
        return align_up(2 * sizeof(unsigned short), sizeof(void*));
    }
    static constexpr std::size_t leaf_node_bytes() {
        return node_header_bytes() + 2 * sizeof(void*) +
               static_cast<std::size_t>(Tree::leaf_slotmax) *
                   sizeof(typename Tree::value_type);
    }
    static constexpr std::size_t inner_node_bytes() {
        return node_header_bytes() +
               static_cast<std::size_t>(Tree::inner_slotmax) * sizeof(std::uint64_t) +
               (static_cast<std::size_t>(Tree::inner_slotmax) + 1) * sizeof(void*);
    }

    Tree tree_;
#endif
    std::size_t n_ = 0;
    std::size_t n_unique_ = 0;
};

} // namespace epsdelta
