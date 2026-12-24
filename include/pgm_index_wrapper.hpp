#pragma once

#ifndef EPSDELTA_HAVE_PGM
#define EPSDELTA_HAVE_PGM 0
#endif

#include "index.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#if EPSDELTA_HAVE_PGM
#include <variant>

#include "pgm/pgm_index.hpp"
#endif

namespace epsdelta {

// Wrapper around the upstream PGM-index (gvinciguerra/PGM-index), available
// only when EPSDELTA_HAVE_PGM is set by CMake (FetchContent succeeded).
//
// Upstream API facts (pinned commit, include/pgm/pgm_index.hpp):
//  - pgm::PGMIndex<K, Epsilon, EpsilonRecursive, Floating>: Epsilon is a
//    *compile-time* template parameter controlling the search-range width.
//    There is no runtime-epsilon constructor, so this wrapper dispatches the
//    requested epsilon to the nearest supported value (log scale) among
//    {4,16,64,256,1024,4096} and exposes actual_epsilon() for honest
//    reporting. Default requested epsilon is 64.
//  - Construction takes a sorted range; search(key) returns ApproxPos
//    {pos, lo, hi} guaranteeing the true position lies in [lo, hi).
//  - size_in_bytes() returns segments.size()*sizeof(Segment) +
//    levels_offsets.size()*sizeof(size_t). size_bytes() below reports
//    exactly that figure: it excludes std::vector capacity slack inside the
//    upstream object (not observable through its public API) and the small
//    wrapper object itself. This is an upstream-defined estimate, not a
//    fabricated constant.
//  - The value numeric_limits<K>::max() (UINT64_MAX here) is reserved as an
//    internal sentinel and the constructor throws if the largest key equals
//    it. We therefore strip trailing UINT64_MAX keys from the array handed
//    to PGM and answer key==UINT64_MAX directly against the full copy.
//
// Out-of-range guard: upstream search() must not be called with
// key == UINT64_MAX (or, on some segment layouts, keys close to it): its
// segment walk compares against the sentinel segment's key (== UINT64_MAX),
// treats it as "<= key", and walks one past the segment vector -- a heap
// out-of-bounds read reproduced under ASan at the pinned commit. Keys above
// the last effective key are answered directly instead (their lower_bound
// in the effective array is effective_n, with or without stripped maxima).
//
// lower_bound(): search() narrows to [lo,hi) of the (possibly truncated)
// array, std::lower_bound finishes inside that window, then the two
// neighbours are verified; on any mismatch we fall back to std::lower_bound
// over the full copy. The fallback also covers duplicate runs, where the
// PGM range is guaranteed to contain *a* match but the first occurrence may
// precede lo.
class PGMIndexWrapper final : public IIndex {
public:
#if EPSDELTA_HAVE_PGM
    using Eps4 = pgm::PGMIndex<std::uint64_t, 4>;
    using Eps16 = pgm::PGMIndex<std::uint64_t, 16>;
    using Eps64 = pgm::PGMIndex<std::uint64_t, 64>;
    using Eps256 = pgm::PGMIndex<std::uint64_t, 256>;
    using Eps1024 = pgm::PGMIndex<std::uint64_t, 1024>;
    using Eps4096 = pgm::PGMIndex<std::uint64_t, 4096>;
    using Variant = std::variant<Eps4, Eps16, Eps64, Eps256, Eps1024, Eps4096>;
#endif

    PGMIndexWrapper() = default;
    explicit PGMIndexWrapper(std::size_t epsilon) : requested_epsilon_(epsilon == 0 ? 64 : epsilon) {}

    void build(const std::vector<std::uint64_t>& data) override {
        data_ = data;
        effective_n_ = data_.size();
        while (effective_n_ > 0 &&
               data_[effective_n_ - 1] == std::numeric_limits<std::uint64_t>::max()) {
            --effective_n_;
        }
#if EPSDELTA_HAVE_PGM
        const std::size_t idx = epsilon_index(requested_epsilon_);
        actual_epsilon_ = kEpsilons[idx];
        auto first = data_.begin();
        auto last = data_.begin() + static_cast<std::ptrdiff_t>(effective_n_);
        // Note: PGM also throws std::overflow_error if a segment intercept
        // exceeds uint32_t, i.e. only for n > ~4e9. Propagated to callers.
        switch (idx) {
            case 0: index_ = Eps4(first, last); break;
            case 1: index_ = Eps16(first, last); break;
            case 2: index_ = Eps64(first, last); break;
            case 3: index_ = Eps256(first, last); break;
            case 4: index_ = Eps1024(first, last); break;
            default: index_ = Eps4096(first, last); break;
        }
#else
        throw std::runtime_error("PGMIndexWrapper: build attempted but PGM-index "
                                 "was not fetched (EPSDELTA_HAVE_PGM=0)");
#endif
    }

    // Stage-1 result of the model: either the answer is already known
    // (resolved), or [lo, hi) is the range in which the answer lies.
    // Mirrors lower_bound() exactly, including the sentinel/overshoot
    // guards, so an external driver can run stage 2 itself and stay
    // bit-identical.
    struct Window {
        bool resolved = false;
        std::size_t pos = 0;
        std::size_t lo = 0;
        std::size_t hi = 0;
    };

    Window window(std::uint64_t key) const {
        Window w;
#if EPSDELTA_HAVE_PGM
        const std::size_t n = data_.size();
        if (n == 0) {
            w.resolved = true;
            w.pos = 0;
            return w;
        }
        if (effective_n_ == 0) {
            w.resolved = true;
            w.pos = 0;
            return w;
        }
        if (key > data_[effective_n_ - 1]) {
            w.resolved = true;
            w.pos = effective_n_;
            return w;
        }
        const pgm::ApproxPos ap = std::visit(
            [key](const auto& ix) { return ix.search(key); }, index_);
        w.lo = std::min(ap.lo, effective_n_);
        w.hi = std::min(std::max(ap.hi, w.lo), effective_n_);
#else
        (void)key;
        throw std::runtime_error("PGMIndexWrapper: PGM-index not available");
#endif
        return w;
    }

    std::size_t lower_bound(std::uint64_t key) const override {
#if EPSDELTA_HAVE_PGM
        const std::size_t n = data_.size();
        if (n == 0) {
            return 0;
        }
        if (effective_n_ == 0) {
            return 0; // empty, or every key is UINT64_MAX and key < UINT64_MAX
        }
        if (key > data_[effective_n_ - 1]) {
            // Above every effective key: first stripped UINT64_MAX if any
            // (key <= UINT64_MAX always), else n. Also avoids the upstream
            // sentinel-segment walk for key == UINT64_MAX (see class notes).
            return effective_n_;
        }
        const pgm::ApproxPos ap = std::visit(
            [key](const auto& ix) { return ix.search(key); }, index_);
        std::size_t lo = std::min(ap.lo, effective_n_);
        std::size_t hi = std::min(std::max(ap.hi, lo), effective_n_);
        std::size_t cand = static_cast<std::size_t>(
            std::lower_bound(data_.begin() + static_cast<std::ptrdiff_t>(lo),
                             data_.begin() + static_cast<std::ptrdiff_t>(hi), key) -
            data_.begin());
        const bool left_ok = (cand == 0 || data_[cand - 1] < key);
        const bool right_ok = (cand == n || data_[cand] >= key);
        if (left_ok && right_ok) {
            return cand;
        }
        return static_cast<std::size_t>(
            std::lower_bound(data_.begin(), data_.end(), key) - data_.begin());
#else
        (void)key;
        throw std::runtime_error("PGMIndexWrapper: PGM-index not available");
#endif
    }

    std::size_t size_bytes() const override {
#if EPSDELTA_HAVE_PGM
        return std::visit([](const auto& ix) { return ix.size_in_bytes(); }, index_);
#else
        return 0;
#endif
    }
    std::size_t data_bytes() const override { return data_.capacity() * sizeof(std::uint64_t); }
    std::size_t element_count() const override { return data_.size(); }
    std::string name() const override { return "PGMIndex"; }
    double max_abs_error() const override {
#if EPSDELTA_HAVE_PGM
        return static_cast<double>(actual_epsilon_);
#else
        return std::numeric_limits<double>::quiet_NaN();
#endif
    }

    const std::vector<std::uint64_t>& data() const { return data_; }
    std::size_t requested_epsilon() const { return requested_epsilon_; }
    std::size_t actual_epsilon() const { return actual_epsilon_; }
    std::size_t effective_n() const { return effective_n_; }

private:
#if EPSDELTA_HAVE_PGM
    static constexpr std::size_t kEpsilons[] = {4, 16, 64, 256, 1024, 4096};

    // Nearest supported epsilon on a log2 scale (ties go to the smaller one,
    // which favours the smaller/faster index over the larger window).
    static std::size_t epsilon_index(std::size_t requested) {
        std::size_t best = 0;
        double best_dist = 1e100;
        const double want = std::log2(static_cast<double>(std::max<std::size_t>(requested, 1)));
        for (std::size_t i = 0; i < sizeof(kEpsilons) / sizeof(kEpsilons[0]); ++i) {
            const double dist = std::abs(want - std::log2(static_cast<double>(kEpsilons[i])));
            if (dist < best_dist) {
                best_dist = dist;
                best = i;
            }
        }
        return best;
    }

    Variant index_{Eps64{}};
#endif
    std::size_t actual_epsilon_ = 64; // declared unguarded: accessor exists in stub builds too
    std::vector<std::uint64_t> data_;
    std::size_t effective_n_ = 0;
    std::size_t requested_epsilon_ = 64;
};

} // namespace epsdelta
