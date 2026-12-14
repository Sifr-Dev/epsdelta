#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace epsdelta {

enum class LastMileMode { Binary, Linear };

inline const char* to_string(LastMileMode mode) {
    return mode == LastMileMode::Binary ? "binary" : "linear";
}

// Abstract exact lower_bound index over a sorted sequence of uint64_t keys.
//
// Contract / preconditions:
//  - build() expects keys sorted in non-decreasing order. Duplicates are
//    tolerated by every implementation (they differ only in how a duplicate
//    run trickles through their internal structures; see TwoStageRMI and
//    TlxBTreeWrapper comments). Unsorted input is undefined behaviour for
//    the model-based indexes, exactly as for std::lower_bound.
//  - lower_bound(key) returns the first position p in [0, n] such that
//    data[p] >= key (p == n iff key exceeds every key), identical to
//    std::distance(data.begin(), std::lower_bound(...)) on the input array.
//
// Memory accounting (used uniformly by benchmark CSV columns):
//  - size_bytes()        : *index-only* overhead beyond the primary key
//                          storage (model structures, tree nodes beyond the
//                          key payload, rank tables, ...). It deliberately
//                          excludes the sorted key array itself when the
//                          index wraps one, so learned indexes are compared
//                          on their genuine extra footprint.
//  - data_bytes()        : bytes of primary key storage. For array-wrapping
//                          indexes this is the stored copy of the keys; for
//                          the self-storing TLX B-tree it is the logical key
//                          payload n*sizeof(uint64_t) inside its leaves.
//  - total_bytes()       : data_bytes() + size_bytes() (TLX overrides it
//                          with its estimated node footprint + rank table).
// All sizes exclude allocator slack unless a class documents otherwise.
struct IIndex {
    virtual ~IIndex() = default;

    virtual void build(const std::vector<std::uint64_t>& data) = 0;
    virtual std::size_t lower_bound(std::uint64_t key) const = 0;
    virtual std::size_t size_bytes() const = 0; // index-only overhead
    virtual std::string name() const = 0;

    virtual std::size_t data_bytes() const = 0;
    virtual std::size_t element_count() const = 0;

    virtual std::size_t total_bytes() const { return data_bytes() + size_bytes(); }
    std::size_t index_only_bytes() const { return size_bytes(); }

    // Worst-case |predicted - true| position error bound, or NaN when the
    // index has no such notion (binary search, B-tree).
    virtual double max_abs_error() const {
        return std::numeric_limits<double>::quiet_NaN();
    }
};

} // namespace epsdelta
