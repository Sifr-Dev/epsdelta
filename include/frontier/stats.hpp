#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace epsdelta {
namespace frontier {

// Summary of one timed repetition: per-query (or per-lane) latencies in ns.
struct LatStats {
    std::size_t count = 0;
    double mean = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double min = 0.0;
    double max = 0.0;
};

inline double percentile_sorted(const std::vector<double>& v, double q) {
    if (v.empty()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    if (v.size() == 1) {
        return v[0];
    }
    const double pos = q * static_cast<double>(v.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(pos));
    const std::size_t hi = std::min(lo + 1, v.size() - 1);
    const double frac = pos - static_cast<double>(lo);
    return v[lo] * (1.0 - frac) + v[hi] * frac;
}

// Sorts a copy: callers keep their raw samples.
inline LatStats summarize(const std::vector<double>& samples) {
    LatStats s;
    s.count = samples.size();
    if (samples.empty()) {
        return s;
    }
    std::vector<double> v = samples;
    std::sort(v.begin(), v.end());
    double sum = 0.0;
    for (double x : v) {
        sum += x;
    }
    s.mean = sum / static_cast<double>(v.size());
    s.min = v.front();
    s.max = v.back();
    s.p50 = percentile_sorted(v, 0.50);
    s.p95 = percentile_sorted(v, 0.95);
    s.p99 = percentile_sorted(v, 0.99);
    return s;
}

struct SpreadStats {
    std::size_t count = 0;
    double median = 0.0;
    double q1 = 0.0;
    double q3 = 0.0;
    double iqr = 0.0;
    double min = 0.0;
    double max = 0.0;
};

// Median/IQR over the per-repetition values (never best-of-N).
inline SpreadStats spread(const std::vector<double>& values) {
    SpreadStats s;
    s.count = values.size();
    if (values.empty()) {
        return s;
    }
    std::vector<double> v = values;
    std::sort(v.begin(), v.end());
    s.median = percentile_sorted(v, 0.50);
    s.q1 = percentile_sorted(v, 0.25);
    s.q3 = percentile_sorted(v, 0.75);
    s.iqr = s.q3 - s.q1;
    s.min = v.front();
    s.max = v.back();
    return s;
}

} // namespace frontier
} // namespace epsdelta
