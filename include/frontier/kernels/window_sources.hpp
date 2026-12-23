#pragma once

// Track B: exact stage-1 window sources for the co-designed kernels.
//
// A "source" answers one question for a query key: is the answer already
// known, or in which half-open range [lo, hi) of the sorted key array must
// the last mile search? Every source here reproduces the *exact* window its
// index wrapper would use, so a kernel built on a source sees the same
// window, the same resolved fast path and the same neighbour-verification
// outcome as the wrapper's own lower_bound(). That is what lets the kernels
// stay bit-identical to std::lower_bound while being measured separately.
//
//   PgmSource      : PGMIndexWrapper::window()   (the wrapper's opaque model
//                    call; kept atomic, so the harness can show exactly what
//                    an uninspectable model stage costs)
//   RmiSource      : TwoStageRMI::plan()         (stepwise bucket search is
//                    still one call here, matching the wrapper)
//   RmiRootSource  : a root model over the RMI's bucket first keys that
//                    replaces the O(log2 B) dependent bucket search with one
//                    small L1-resident search plus a bounded local search.
//                    The window it derives is byte-identical to plan()'s,
//                    which the self-test checks against bucket_index_for().
//
// The root also keeps a *packed* copy of the bucket first keys. The wrapper's
// bucket table stores 80 bytes per bucket (two long doubles plus bounds), so a
// 64-byte line holds 0.8 buckets and a dependent binary search over it misses
// on nearly every probe. The packed array is 8 bytes per bucket: eight keys
// per line, an L2-resident footprint at any realistic bucket count, and the
// local search becomes a handful of L1/L2 probes. It costs 8 bytes per bucket
// (10 percent of the 80-byte BucketInfo) and is charged in size_bytes().
//
// Space accounting for the root model is reported through size_bytes() so it
// lands in the same index-only-bytes-per-key table as the published models.

#include "frontier/kernels/simd_window.hpp"
#include "pgm_index_wrapper.hpp"
#include "two_stage_rmi.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace epsdelta {
namespace frontier {
namespace kernels {

// Stage-1 answer. `resolved` short-circuits the last mile.
struct Stage1Result {
    bool resolved = false;
    std::size_t pos = 0; // valid when resolved
    std::size_t lo = 0;
    std::size_t hi = 0;
};

// Neighbour verification shared by every kernel and every source: the window
// proves the answer only for keys present in the segment, so the two
// neighbours are checked and a whole-array lower_bound rescues the rest
// (missing keys whose interpolated error exceeds the segment extremes,
// duplicate runs straddling a boundary, resolution surprises). Identical in
// structure to PGMIndexWrapper::lower_bound and TwoStageRMI::lower_bound.
inline std::size_t verify_or_full(const std::uint64_t* keys, std::size_t n, std::size_t cand,
                                  std::uint64_t key, bool* fell_back) noexcept {
    const bool left_ok = (cand == 0) || (keys[cand - 1] < key);
    const bool right_ok = (cand == n) || (keys[cand] >= key);
    if (left_ok && right_ok) {
        return cand;
    }
    if (fell_back != nullptr) {
        *fell_back = true;
    }
    return static_cast<std::size_t>(std::lower_bound(keys, keys + n, key) - keys);
}

// ---------------------------------------------------------------------------
// PGM
// ---------------------------------------------------------------------------
class PgmSource {
public:
    PgmSource(const PGMIndexWrapper& pgm, const std::uint64_t* keys)
        : pgm_(pgm), keys_(keys), n_(keys == nullptr ? 0 : pgm.data().size()) {}

    Stage1Result stage1(std::uint64_t key) const {
        Stage1Result r;
        const PGMIndexWrapper::Window w = pgm_.window(key);
        r.resolved = w.resolved;
        r.pos = w.pos;
        r.lo = w.lo;
        r.hi = w.hi;
        return r;
    }

    const std::uint64_t* keys() const { return keys_; }
    std::size_t n() const { return n_; }

private:
    const PGMIndexWrapper& pgm_;
    const std::uint64_t* keys_;
    std::size_t n_;
};

// ---------------------------------------------------------------------------
// Two-stage RMI, atomic stage 1 (the wrapper's own plan() call)
// ---------------------------------------------------------------------------
class RmiSource {
public:
    RmiSource(const TwoStageRMI& rmi, const std::uint64_t* keys)
        : rmi_(rmi), keys_(keys), n_(keys == nullptr ? 0 : rmi.data().size()) {}

    Stage1Result stage1(std::uint64_t key) const {
        Stage1Result r;
        if (n_ == 0) {
            r.resolved = true;
            return r;
        }
        const TwoStageRMI::Plan p = rmi_.plan(key);
        r.lo = p.lo;
        r.hi = p.hi;
        return r;
    }

    const std::uint64_t* keys() const { return keys_; }
    std::size_t n() const { return n_; }

private:
    const TwoStageRMI& rmi_;
    const std::uint64_t* keys_;
    std::size_t n_;
};

// ---------------------------------------------------------------------------
// Root model over RMI bucket first keys
// ---------------------------------------------------------------------------
//
// RMI's stage 1 is a binary search over B bucket first keys: log2(B)
// *dependent* probes, each into a table of B * sizeof(BucketInfo) bytes
// (1.31 MiB at B = 16384), which is exactly the "model-eval bound" a learned
// index cannot hide behind memory parallelism. The published recursive model
// index does not pay that: it has a top level. This class is that top level.
//
// Layout: the B buckets are split into R contiguous equal-count runs; each
// run gets one linear model bucket ~= a + b * (key - first_key) trained by
// least squares over its buckets' first keys, plus the *exact* integer error
// extremes of that same integer prediction over those same keys (the trick
// TwoStageRMI already uses, so training and query agree bit for bit).
//
// For a key between bucket first keys k_i <= key < k_{i+1} the true bucket is
// i and the linear model's value lies between f(k_i) and f(k_{i+1}), so
//     i is in [ f(key) - max_err - 1 , f(key) - min_err ]
// where min_err/max_err are the global extremes over all bucket first keys.
// The local search then walks that (small) bucket range for the last
// first_key <= key, which is exactly TwoStageRMI::bucket_index_for().
class RmiRootModel {
public:
    struct Segment {
        std::uint64_t first_key = 0;
        double slope = 0.0;
        double intercept = 0.0;
        std::uint32_t b_start = 0; // first bucket covered
        std::uint32_t b_end = 0;   // one past the last bucket covered
        std::int32_t min_err = 0;
        std::int32_t max_err = 0;
    };

    RmiRootModel() = default;

    // `segments` is the target number of root segments (buckets must exceed
    // it by a comfortable factor for the local search to be short).
    void build(const std::vector<TwoStageRMI::BucketInfo>& buckets, std::size_t segments) {
        segments_.clear();
        first_keys_.clear();
        const std::size_t nb = buckets.size();
        if (nb == 0) {
            return;
        }
        first_keys_.reserve(nb);
        for (const auto& b : buckets) {
            first_keys_.push_back(b.first_key);
        }
        const std::size_t r = std::max<std::size_t>(1, std::min(segments, nb));
        segments_.reserve(r);
        for (std::size_t s = 0; s < r; ++s) {
            const std::size_t b0 = (s * nb) / r;
            const std::size_t b1 = ((s + 1) * nb) / r;
            segments_.push_back(train_segment(buckets, b0, b1));
        }
        global_min_err_ = std::numeric_limits<std::int32_t>::max();
        global_max_err_ = std::numeric_limits<std::int32_t>::min();
        for (const Segment& seg : segments_) {
            global_min_err_ = std::min(global_min_err_, seg.min_err);
            global_max_err_ = std::max(global_max_err_, seg.max_err);
        }
        nb_ = nb;
    }

    std::size_t bucket_count() const { return nb_; }
    std::size_t segment_count() const { return segments_.size(); }
    std::size_t size_bytes() const {
        return segments_.size() * sizeof(Segment) + first_keys_.capacity() * sizeof(std::uint64_t);
    }

    // Exact bucket index for a key, matching TwoStageRMI::bucket_index_for.
    std::size_t bucket_for(std::uint64_t key,
                           const std::vector<TwoStageRMI::BucketInfo>& buckets) const {
        (void)buckets; // the packed first_keys_ copy is what the local search walks
        if (nb_ == 0 || segments_.empty()) {
            return 0;
        }
        // Locate the root segment: last segment whose first_key <= key.
        std::size_t slo = 0;
        std::size_t shi = segments_.size();
        while (slo < shi) {
            const std::size_t mid = slo + (shi - slo) / 2;
            if (segments_[mid].first_key <= key) {
                slo = mid + 1;
            } else {
                shi = mid;
            }
        }
        const std::size_t si = slo == 0 ? 0 : slo - 1;
        const Segment& seg = segments_[si];
        const double f = seg.intercept +
                         seg.slope * static_cast<double>(static_cast<__int128>(key) -
                                                         static_cast<__int128>(seg.first_key));
        std::int64_t pred = static_cast<std::int64_t>(f);
        if (pred < std::numeric_limits<std::int64_t>::min() / 4) {
            pred = 0;
        }
        if (pred > static_cast<std::int64_t>(nb_) * 4) {
            pred = static_cast<std::int64_t>(nb_) * 4;
        }
        // Candidate bucket range [lo, hi] (inclusive), clamped into the
        // segment's own buckets so the local search can never leave the
        // segment, then into the array. A model value far outside the
        // segment (a key at the extreme of the uint64 range) collapses to the
        // segment's boundary bucket, which is the correct answer there.
        const std::int64_t seg_lo = static_cast<std::int64_t>(seg.b_start);
        const std::int64_t seg_hi = static_cast<std::int64_t>(seg.b_end) - 1;
        // Per-segment error extremes, not global ones: the bracket only has to
        // hold inside this segment, and the clamp to the segment bounds covers
        // the one bucket interval that straddles the segment end.
        std::int64_t lo = pred - seg.max_err - 1;
        std::int64_t hi = pred - seg.min_err;
        lo = std::clamp<std::int64_t>(lo, seg_lo, seg_hi);
        hi = std::clamp<std::int64_t>(hi, seg_lo, seg_hi);
        if (hi < lo) {
            hi = lo;
        }
        // Last bucket in [lo, hi] whose first_key <= key, over the packed
        // first-key array (8 keys per 64-byte line).
        std::size_t b = static_cast<std::size_t>(lo);
        std::size_t bh = static_cast<std::size_t>(hi) + 1;
        std::size_t win = b;
        while (b < bh) {
            const std::size_t mid = b + (bh - b) / 2;
            if (first_keys_[mid] <= key) {
                win = mid;
                b = mid + 1;
            } else {
                bh = mid;
            }
        }
        return win;
    }

private:
    static Segment train_segment(const std::vector<TwoStageRMI::BucketInfo>& buckets,
                                 std::size_t b0, std::size_t b1) {
        Segment seg;
        seg.b_start = static_cast<std::uint32_t>(b0);
        seg.b_end = static_cast<std::uint32_t>(b1);
        seg.first_key = buckets[b0].first_key;
        const std::size_t cnt = b1 - b0;
        long double mean_x = 0.0L;
        long double mean_y = 0.0L;
        for (std::size_t b = b0; b < b1; ++b) {
            mean_x += static_cast<long double>(buckets[b].first_key - seg.first_key);
            mean_y += static_cast<long double>(b);
        }
        mean_x /= static_cast<long double>(cnt);
        mean_y /= static_cast<long double>(cnt);
        long double sxx = 0.0L;
        long double sxy = 0.0L;
        for (std::size_t b = b0; b < b1; ++b) {
            const long double dx =
                static_cast<long double>(buckets[b].first_key - seg.first_key) - mean_x;
            const long double dy = static_cast<long double>(b) - mean_y;
            sxx += dx * dx;
            sxy += dx * dy;
        }
        const long double slope = (sxx == 0.0L) ? 0.0L : (sxy / sxx);
        seg.slope = static_cast<double>(slope);
        seg.intercept = static_cast<double>(mean_y - slope * mean_x);
        std::int32_t mn = std::numeric_limits<std::int32_t>::max();
        std::int32_t mx = std::numeric_limits<std::int32_t>::min();
        for (std::size_t b = b0; b < b1; ++b) {
            const double f = seg.intercept +
                             seg.slope * static_cast<double>(static_cast<__int128>(buckets[b].first_key) -
                                                             static_cast<__int128>(seg.first_key));
            const std::int64_t pred = static_cast<std::int64_t>(f);
            const std::int64_t err = pred - static_cast<std::int64_t>(b);
            mn = std::min<std::int32_t>(mn, static_cast<std::int32_t>(std::max<std::int64_t>(
                                                std::numeric_limits<std::int32_t>::min(),
                                                std::min<std::int64_t>(std::numeric_limits<std::int32_t>::max(), err))));
            mx = std::max<std::int32_t>(mx, static_cast<std::int32_t>(std::max<std::int64_t>(
                                                std::numeric_limits<std::int32_t>::min(),
                                                std::min<std::int64_t>(std::numeric_limits<std::int32_t>::max(), err))));
        }
        seg.min_err = mn;
        seg.max_err = mx;
        return seg;
    }

    std::vector<Segment> segments_;
    std::vector<std::uint64_t> first_keys_; // packed bucket first keys (8 B each)
    std::size_t nb_ = 0;
    std::int32_t global_min_err_ = 0;
    std::int32_t global_max_err_ = 0;
};

// RMI with the root model as stage 1. The window comes from the same
// predict_position()/window_bounds() accessors the wrapper uses, so it is
// byte-identical to plan()'s window whenever the bucket matches.
class RmiRootSource {
public:
    RmiRootSource(const TwoStageRMI& rmi, const RmiRootModel& root, const std::uint64_t* keys)
        : rmi_(rmi), root_(root), keys_(keys), n_(keys == nullptr ? 0 : rmi.data().size()) {}

    Stage1Result stage1(std::uint64_t key) const {
        Stage1Result r;
        if (n_ == 0 || rmi_.buckets().empty()) {
            r.resolved = true;
            return r;
        }
        const std::size_t b = root_.bucket_for(key, rmi_.buckets());
        const TwoStageRMI::BucketInfo& bucket = rmi_.buckets()[b];
        const std::int64_t pred = rmi_.predict_position(bucket, key);
        rmi_.window_bounds(bucket, pred, r.lo, r.hi);
        return r;
    }

    const std::uint64_t* keys() const { return keys_; }
    std::size_t n() const { return n_; }

private:
    const TwoStageRMI& rmi_;
    const RmiRootModel& root_;
    const std::uint64_t* keys_;
    std::size_t n_;
};

// ---------------------------------------------------------------------------
// B2: 64-byte line prefetching of a window, deduplicated across lanes
// ---------------------------------------------------------------------------
//
// Prefetch granularity is the cache line, not the key: a 129-key window
// spans 17 lines, and issuing 17 line prefetches is what turns the window
// into a wide parallel fetch. Duplicates are suppressed with a small ring of
// the last line indices issued, so overlapping windows (duplicate runs, two
// lanes predicted into the same region) do not spend request slots twice.
class LinePrefetcher {
public:
    static constexpr std::size_t kRing = 8;
    static constexpr std::size_t kEmpty = std::numeric_limits<std::size_t>::max();

    LinePrefetcher() { reset(); }

    void reset() {
        for (std::size_t i = 0; i < kRing; ++i) {
            ring_[i] = kEmpty;
        }
        next_ = 0;
        issued_ = 0;
        dedup_hits_ = 0;
    }

    // Prefetch every 64-byte line covering keys[lo, hi).
    void prefetch_window(const std::uint64_t* keys, std::size_t lo, std::size_t hi) {
        if (lo >= hi) {
            return;
        }
        const std::size_t first = lo >> 3;      // 8 keys per 64-byte line
        const std::size_t last = (hi - 1) >> 3;
        for (std::size_t line = first; line <= last; ++line) {
            bool seen = false;
            for (std::size_t i = 0; i < kRing; ++i) {
                if (ring_[i] == line) {
                    seen = true;
                    break;
                }
            }
            if (seen) {
                ++dedup_hits_;
                continue;
            }
            __builtin_prefetch(keys + line * 8, 0, 3);
            ring_[next_] = line;
            next_ = (next_ + 1) & (kRing - 1);
            ++issued_;
        }
    }

    // Lines covering [lo, hi) without issuing anything (for accounting).
    static std::size_t window_lines(std::size_t lo, std::size_t hi) {
        if (lo >= hi) {
            return 0;
        }
        return ((hi - 1) >> 3) - (lo >> 3) + 1;
    }

    std::size_t issued() const { return issued_; }
    std::size_t dedup_hits() const { return dedup_hits_; }

private:
    std::size_t ring_[kRing];
    std::size_t next_ = 0;
    std::size_t issued_ = 0;
    std::size_t dedup_hits_ = 0;
};

} // namespace kernels
} // namespace frontier
} // namespace epsdelta
