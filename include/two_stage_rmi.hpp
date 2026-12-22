#pragma once

#include "index.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace epsdelta {

// Two-stage recursive-model-index style structure with *exact* bounds.
//
// Layout: the sorted keys are partitioned into B contiguous, equal-count
// segments ("buckets"). Each bucket stores one linear model
//     predicted_pos(key) ~= intercept + slope * (key - first_key)
// trained by ordinary least squares (long double) over (key-offset, position)
// pairs of its segment, plus the exact integer error extremes
//     min_err <= predicted_pos(k) - pos(k) <= max_err
// computed *after* training by evaluating the very same integer prediction
// function used at lookup time over every key of the segment. Storing the
// realised (rounded-prediction) errors rather than a floating-point bound
// makes the window derivation immune to rounding drift between train/query.
//
// Lookup:
//  1. Stage 1: bucket = last bucket whose first_key <= key (binary search
//     over bucket first keys; bucket 0 for key < first key).
//  2. Predict pos in that bucket's model, form the exact window
//     [pred - max_err, pred - min_err] (inclusive), clamp it to the bucket
//     segment, and run the configured last-mile search (binary or linear)
//     inside the window.
//  3. Safety net: verify the two neighbours of the candidate. If either
//     check fails, fall back to a whole-array std::lower_bound. The window
//     proof covers keys present in the segment; the net covers (a) missing
//     keys whose interpolated error can exceed the segment extremes,
//     (b) duplicate runs straddling a bucket boundary (true lower_bound may
//     lie in an earlier bucket), and (c) any rounding surprise. The fallback
//     is expected to be vanishingly rare on unique sorted data.
class TwoStageRMI final : public IIndex {
public:
    struct Params {
        std::size_t buckets = 1024;
        LastMileMode mode = LastMileMode::Binary;
    };

    struct BucketInfo {
        std::size_t seg_start = 0; // inclusive position in the sorted array
        std::size_t seg_end = 0;   // exclusive
        std::uint64_t first_key = 0;
        long double slope = 0.0L;     // positions per unit of (key-first_key)
        long double intercept = 0.0L; // predicted position at key == first_key
        std::int64_t min_err = 0;     // min over segment of (pred - pos)
        std::int64_t max_err = 0;     // max over segment of (pred - pos)
    };

    struct BucketError {
        std::int64_t min_err = 0;
        std::int64_t max_err = 0;
        std::int64_t max_abs_err = 0;
    };

    TwoStageRMI() = default;
    explicit TwoStageRMI(Params params) : params_(params) {}
    TwoStageRMI(std::size_t buckets, LastMileMode mode) : params_{buckets, mode} {}

    void build(const std::vector<std::uint64_t>& data) override {
        data_ = data;
        buckets_.clear();
        max_abs_error_ = 0;
        const std::size_t n = data_.size();
        if (n == 0) {
            return;
        }
        // Never keep empty buckets: B > n degenerates to one key per bucket.
        const std::size_t b_eff = std::max<std::size_t>(1, std::min(params_.buckets, n));
        buckets_.reserve(b_eff);
        for (std::size_t b = 0; b < b_eff; ++b) {
            // __int128 products: b*n cannot overflow even for huge n.
            const std::size_t s = static_cast<std::size_t>(
                (static_cast<unsigned __int128>(b) * static_cast<unsigned __int128>(n)) / b_eff);
            const std::size_t e = static_cast<std::size_t>(
                (static_cast<unsigned __int128>(b + 1) * static_cast<unsigned __int128>(n)) / b_eff);
            buckets_.push_back(train_bucket(s, e));
        }
    }

    // Stage-1 result: resolved bucket plus the exact search window inside it.
    // Exposed so an external driver (the frontier harness) can run the model
    // evaluation and the window search as separate, interleavable phases
    // while staying bit-identical to lower_bound().
    struct Plan {
        std::size_t bucket = 0;    // resolved bucket index
        std::int64_t pred = 0;     // integer model prediction
        std::size_t lo = 0;        // window start (inclusive), clamped to segment
        std::size_t hi = 0;        // window end (exclusive), clamped to segment
    };

    Plan plan(std::uint64_t key) const {
        Plan p;
        if (buckets_.empty()) {
            return p;
        }
        p.bucket = bucket_for_key(key);
        const BucketInfo& bucket = buckets_[p.bucket];
        p.pred = predict_position(bucket, key);
        window_bounds(bucket, p.pred, p.lo, p.hi);
        return p;
    }

    // Window [lo, hi) in which a present key's true position must lie; the
    // single definition used by both lower_bound() and plan().
    void window_bounds(const BucketInfo& bucket, std::int64_t pred, std::size_t& lo,
                       std::size_t& hi) const {
        const __int128 lo128 = static_cast<__int128>(pred) - bucket.max_err;
        const __int128 hi128 = static_cast<__int128>(pred) - bucket.min_err; // inclusive
        lo = clamp_to_segment(lo128, bucket);
        hi = clamp_to_segment(hi128 + 1, bucket); // exclusive
        if (hi < lo) {
            hi = lo;
        }
    }

    std::int64_t predict_position(const BucketInfo& bucket, std::uint64_t key) const {
        return predict(bucket, key);
    }
    std::size_t bucket_index_for(std::uint64_t key) const { return bucket_for_key(key); }

    std::size_t lower_bound(std::uint64_t key) const override {
        const std::size_t n = data_.size();
        if (n == 0 || buckets_.empty()) {
            return 0;
        }
        const Plan p = plan(key);
        const std::size_t lo = p.lo;
        const std::size_t hi = p.hi;

        std::size_t cand = 0;
        if (params_.mode == LastMileMode::Linear) {
            cand = lo;
            while (cand < hi && data_[cand] < key) {
                ++cand;
            }
        } else {
            cand = static_cast<std::size_t>(
                std::lower_bound(data_.begin() + static_cast<std::ptrdiff_t>(lo),
                                 data_.begin() + static_cast<std::ptrdiff_t>(hi), key) -
                data_.begin());
        }

        // Neighbour verification makes the result exact regardless of how
        // the window was derived; see the class comment for when it fires.
        const bool left_ok = (cand == 0 || data_[cand - 1] < key);
        const bool right_ok = (cand == n || data_[cand] >= key);
        if (left_ok && right_ok) {
            return cand;
        }
        return static_cast<std::size_t>(
            std::lower_bound(data_.begin(), data_.end(), key) - data_.begin());
    }

    std::size_t size_bytes() const override { return buckets_.size() * sizeof(BucketInfo); }
    std::size_t data_bytes() const override { return data_.capacity() * sizeof(std::uint64_t); }
    std::size_t element_count() const override { return data_.size(); }
    std::string name() const override { return "TwoStageRMI"; }
    double max_abs_error() const override { return static_cast<double>(max_abs_error_); }

    const Params& params() const { return params_; }
    const std::vector<BucketInfo>& buckets() const { return buckets_; }
    const std::vector<std::uint64_t>& data() const { return data_; }
    std::size_t bucket_count() const { return buckets_.size(); }

    std::vector<BucketError> bucket_errors() const {
        std::vector<BucketError> out;
        out.reserve(buckets_.size());
        for (const BucketInfo& b : buckets_) {
            const std::int64_t m = std::max(abs64(b.min_err), abs64(b.max_err));
            out.push_back(BucketError{b.min_err, b.max_err, m});
        }
        return out;
    }

private:
    static std::int64_t abs64(std::int64_t v) {
        // Errors are bounded by ~2n in magnitude, far from INT64_MIN.
        return v < 0 ? -v : v;
    }

    // Integer prediction actually used at query time (round-to-nearest).
    // Training measures errors against this exact function.
    std::int64_t predict(const BucketInfo& bucket, std::uint64_t key) const {
        const __int128 delta128 =
            static_cast<__int128>(key) - static_cast<__int128>(bucket.first_key);
        const long double delta = static_cast<long double>(delta128);
        long double p = bucket.intercept + bucket.slope * delta;
        // Clamp in long double before llroundl: extrapolated predictions for
        // keys far outside the bucket (e.g. UINT64_MAX) must never overflow.
        const long double lim =
            2.0L * (static_cast<long double>(data_.size()) + 16.0L) + 16.0L;
        if (p < -lim) {
            p = -lim;
        } else if (p > lim) {
            p = lim;
        }
        return static_cast<std::int64_t>(std::llround(p));
    }

    static std::size_t clamp_to_segment(__int128 v, const BucketInfo& bucket) {
        if (v < static_cast<__int128>(bucket.seg_start)) {
            return bucket.seg_start;
        }
        if (v > static_cast<__int128>(bucket.seg_end)) {
            return bucket.seg_end;
        }
        return static_cast<std::size_t>(v);
    }

    std::size_t bucket_for_key(std::uint64_t key) const {
        // upper_bound over bucket first keys, minus one (clamped to bucket 0).
        std::size_t lo = 0;
        std::size_t hi = buckets_.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (buckets_[mid].first_key <= key) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return lo == 0 ? 0 : lo - 1;
    }

    BucketInfo train_bucket(std::size_t s, std::size_t e) {
        BucketInfo bucket;
        bucket.seg_start = s;
        bucket.seg_end = e;
        bucket.first_key = data_[s];

        // Pass 1: means over (x = key-first_key, y = position).
        long double mean_x = 0.0L;
        long double mean_y = 0.0L;
        for (std::size_t i = s; i < e; ++i) {
            mean_x += static_cast<long double>(data_[i] - bucket.first_key);
            mean_y += static_cast<long double>(i);
        }
        const long double cnt = static_cast<long double>(e - s);
        mean_x /= cnt;
        mean_y /= cnt;

        // Pass 2: centred sums (numerically far safer than E[x^2]-mean^2
        // when key offsets reach 2^64).
        long double sxx = 0.0L;
        long double sxy = 0.0L;
        for (std::size_t i = s; i < e; ++i) {
            const long double dx =
                static_cast<long double>(data_[i] - bucket.first_key) - mean_x;
            const long double dy = static_cast<long double>(i) - mean_y;
            sxx += dx * dx;
            sxy += dx * dy;
        }
        // Sxx == 0 iff every key in the segment is identical (duplicate run):
        // the optimal model is then the constant mean position.
        bucket.slope = (sxx == 0.0L) ? 0.0L : (sxy / sxx);
        bucket.intercept = mean_y - bucket.slope * mean_x;

        // Pass 3: exact integer error extremes under the query-time predictor.
        std::int64_t min_err = std::numeric_limits<std::int64_t>::max();
        std::int64_t max_err = std::numeric_limits<std::int64_t>::min();
        for (std::size_t i = s; i < e; ++i) {
            const __int128 err = static_cast<__int128>(predict(bucket, data_[i])) -
                                 static_cast<__int128>(i);
            const std::int64_t err64 = static_cast<std::int64_t>(err);
            min_err = std::min(min_err, err64);
            max_err = std::max(max_err, err64);
        }
        bucket.min_err = min_err;
        bucket.max_err = max_err;
        max_abs_error_ = std::max(max_abs_error_, std::size_t(std::max(abs64(min_err), abs64(max_err))));
        return bucket;
    }

    Params params_;
    std::vector<std::uint64_t> data_;
    std::vector<BucketInfo> buckets_;
    std::size_t max_abs_error_ = 0;
};

} // namespace epsdelta
