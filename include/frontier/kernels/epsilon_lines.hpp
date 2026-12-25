#pragma once

// Execution-layer kernel, variant B3: cache-line-aware epsilon.
//
// Published learned indexes tune epsilon for *search width*, i.e. for the
// tail of the last-mile search, and then report the space those segments
// cost. On a modern core the last mile is not a latency problem, it is a
// transaction problem: what costs time is how many 64-byte lines the query
// touches, and the model stage's dependent probe path touches lines of its
// own. Those two terms move in opposite directions with epsilon:
//
//   window lines grow linearly with epsilon  (a 2*eps+1 window is
//     (2*eps+1)/8 lines, halved again by the SIMD scan's early exit);
//   model lines grow like log2(number of segments) minus whatever the top of
//     the model tree keeps resident in L1/L2, and the segment count grows as
//     1/epsilon.
//
// So total expected LLC transactions per query has an interior minimum that
// is *not* where the published epsilon sits. This header makes the trade
// explicit and ranks the candidate points; the sweep mode in the driver
// measures the same curve so the ranking can be checked instead of trusted.
//
// The numbers here are predictions. Nothing in the report is taken from this
// model: every claim is backed by the measured sweep. The model's job is to
// say *why* the measured minimum is where it is.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace epsdelta {
namespace frontier {
namespace kernels {

// Working-set sizes used by the residency term, from the host probe receipts
// of this machine (AMD Ryzen 7 7435HS: 32 KiB L1D per core, 1 MiB L2 per
// core, 16 MiB L3 shared). The model table entries are 32 bytes (PGM
// segment) or 80 bytes (RMI BucketInfo), so a 64-byte line holds 2 or 0.8 of
// them.
struct CacheGeometry {
    double l1_bytes = 32.0 * 1024.0;
    double l2_bytes = 1024.0 * 1024.0;
    double line_bytes = 64.0;
};

// Expected number of 64-byte lines a SIMD early-exit scan touches for a
// window of `window_keys` keys whose answer offset is uniform in the window.
// One line minimum, then half the window, plus the probability that the scan
// start straddles a line (7/16 of a line on average).
inline double expected_window_lines(std::size_t window_keys, double line_bytes = 64.0) {
    const double keys_per_line = line_bytes / 8.0;
    if (window_keys == 0) {
        return 0.0;
    }
    const double half_window = static_cast<double>(window_keys) / 2.0;
    return 1.0 + half_window / keys_per_line + (keys_per_line - 1.0) / (2.0 * keys_per_line);
}

// Worst case (no early exit): every line of the window plus the straddle.
inline double full_window_lines(std::size_t window_keys, double line_bytes = 64.0) {
    if (window_keys == 0) {
        return 0.0;
    }
    const double keys_per_line = line_bytes / 8.0;
    return 1.0 + static_cast<double>(window_keys) / keys_per_line;
}

// Expected LLC (non-resident) lines on the model stage's dependent path.
// A binary search over `entries` entries touches log2(entries) distinct
// lines; the top levels stay resident, which removes roughly
// log2(resident_lines) of them.
inline double expected_model_llc_lines(double entries, double entry_bytes,
                                       const CacheGeometry& g = CacheGeometry{}) {
    if (entries <= 1.0) {
        return 0.0;
    }
    const double total_lines = entries * entry_bytes / g.line_bytes;
    const double resident_lines = (g.l1_bytes + g.l2_bytes) / g.line_bytes;
    const double depth = std::log2(entries);
    const double resident_depth = std::log2(resident_lines * 2.0); // 2 entries/line
    const double llc = depth - resident_depth;
    (void)total_lines;
    return llc > 1.0 ? llc : 1.0;
}

// One candidate operating point of a learned index family.
struct EpsilonPoint {
    const char* family = "pgm";   // "pgm" or "rmi"
    std::size_t knob = 0;         // epsilon for pgm, bucket count for rmi
    std::size_t n = 0;
    std::size_t window_keys = 0;         // worst-case window width
    std::size_t segments = 0;            // model entries on the search path
    double entry_bytes = 32.0;
    std::size_t model_bytes = 0;         // index-only bytes (measured)
    double window_lines = 0.0;           // expected, early exit
    double window_lines_full = 0.0;      // worst case
    double model_lines = 0.0;            // expected LLC lines
    double total_lines = 0.0;            // expected LLC transactions per query
    double bytes_per_key = 0.0;
};

// PGM: one segment per ~2*epsilon keys, 32 bytes per segment.
inline EpsilonPoint pgm_point(std::size_t n, std::size_t eps, std::size_t model_bytes) {
    EpsilonPoint p;
    p.family = "pgm";
    p.knob = eps;
    p.n = n;
    p.window_keys = 2 * eps + 1;
    p.segments = (n + 2 * eps) / (2 * eps + 1);
    p.entry_bytes = 32.0;
    p.model_bytes = model_bytes;
    p.window_lines = expected_window_lines(p.window_keys);
    p.window_lines_full = full_window_lines(p.window_keys);
    p.model_lines = expected_model_llc_lines(static_cast<double>(p.segments), p.entry_bytes);
    p.total_lines = p.window_lines + p.model_lines;
    p.bytes_per_key = n == 0 ? 0.0 : static_cast<double>(model_bytes) / static_cast<double>(n);
    return p;
}

// RMI: one BucketInfo per bucket, the window is the bucket's realised error
// range (measured, not bounded), the search path is a binary search over the
// bucket first keys.
inline EpsilonPoint rmi_point(std::size_t n, std::size_t buckets, std::size_t model_bytes,
                              std::size_t median_window_keys, std::size_t root_segments) {
    EpsilonPoint p;
    p.family = "rmi";
    p.knob = buckets;
    p.n = n;
    p.window_keys = median_window_keys;
    p.segments = buckets;
    p.entry_bytes = 80.0;
    p.model_bytes = model_bytes;
    p.window_lines = expected_window_lines(p.window_keys);
    p.window_lines_full = full_window_lines(p.window_keys);
    const double bucket_lines =
        expected_model_llc_lines(static_cast<double>(buckets), p.entry_bytes);
    // With the root model the search path is a small L1-resident segment
    // search plus a local bucket search over the predicted error range; the
    // local range is a handful of lines that the L2 already holds, so the
    // LLC term collapses to about one line (the first touch of the range).
    p.model_lines = bucket_lines;
    if (root_segments > 0) {
        p.model_lines = 1.0;
    }
    p.total_lines = p.window_lines + p.model_lines;
    p.bytes_per_key = n == 0 ? 0.0 : static_cast<double>(model_bytes) / static_cast<double>(n);
    return p;
}

// Chooses the point with the fewest expected LLC transactions per query
// among the points whose index fits `max_bytes_per_key`.
inline const EpsilonPoint* choose_point(const std::vector<EpsilonPoint>& points,
                                        double max_bytes_per_key) {
    const EpsilonPoint* best = nullptr;
    for (const EpsilonPoint& p : points) {
        if (p.bytes_per_key > max_bytes_per_key) {
            continue;
        }
        if (best == nullptr || p.total_lines < best->total_lines) {
            best = &p;
        }
    }
    return best;
}

} // namespace kernels
} // namespace frontier
} // namespace epsdelta
