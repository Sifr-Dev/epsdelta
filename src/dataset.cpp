#include "dataset.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>

namespace epsdelta {
namespace {

std::uint64_t uniform_below(std::mt19937_64& rng, std::uint64_t bound) {
    // bound > 0; modulo bias is irrelevant for synthetic/query generation.
    return bound <= 1 ? 0 : (rng() % bound);
}

double uniform_double(std::mt19937_64& rng) {
    // 53-bit mantissa draw in [0,1).
    return static_cast<double>(rng() >> 11) * (1.0 / 9007199254740992.0);
}

// One Box-Muller gaussian draw (deterministic; avoids std::normal_distribution
// whose algorithm is implementation-defined).
double gaussian(std::mt19937_64& rng) {
    double u1 = uniform_double(rng);
    while (u1 <= 0.0) {
        u1 = uniform_double(rng);
    }
    const double u2 = uniform_double(rng);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * 3.14159265358979323846 * u2);
}

Keys sorted_unique(Keys keys) {
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

bool contains(const Keys& sorted_data, std::uint64_t v) {
    return std::binary_search(sorted_data.begin(), sorted_data.end(), v);
}

} // namespace

Keys load_binary_u64(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw std::runtime_error("cannot open data file: " + path);
    }
    const std::streamoff bytes = in.tellg();
    if (bytes < 0 || (bytes % static_cast<std::streamoff>(sizeof(std::uint64_t))) != 0) {
        throw std::runtime_error("data file size is not a multiple of 8 bytes: " + path);
    }
    Keys keys(static_cast<std::size_t>(bytes) / sizeof(std::uint64_t));
    in.seekg(0, std::ios::beg);
    if (!keys.empty() &&
        !in.read(reinterpret_cast<char*>(keys.data()),
                 static_cast<std::streamsize>(keys.size() * sizeof(std::uint64_t)))) {
        throw std::runtime_error("failed to read data file: " + path);
    }
    // SOSD count-header detection: file_size == 8*(first_u64 + 1) exactly,
    // i.e. first_u64 == (number of u64s) - 1. See dataset.hpp for the
    // pure-raw false-positive caveat (first key == N-1).
    if (keys.size() >= 2 && keys[0] == static_cast<std::uint64_t>(keys.size() - 1)) {
        keys.erase(keys.begin());
    }
    return keys;
}

PrepareStats sort_and_dedup(Keys& keys) {
    PrepareStats stats;
    stats.was_sorted = std::is_sorted(keys.begin(), keys.end());
    stats.was_unique = std::adjacent_find(keys.begin(), keys.end()) == keys.end();
    const std::size_t before = keys.size();
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    stats.duplicates_removed = before - keys.size();
    return stats;
}

Keys first_n(const Keys& sorted_keys, std::size_t n_limit) {
    if (n_limit == 0 || n_limit >= sorted_keys.size()) {
        return sorted_keys;
    }
    return Keys(sorted_keys.begin(), sorted_keys.begin() + static_cast<std::ptrdiff_t>(n_limit));
}

QuerySets generate_queries(const Keys& sorted_data, std::size_t per_kind, std::uint64_t seed) {
    QuerySets out;
    out.existing.reserve(per_kind);
    out.missing.reserve(per_kind);
    std::mt19937_64 rng(seed);

    if (!sorted_data.empty()) {
        for (std::size_t i = 0; i < per_kind; ++i) {
            out.existing.push_back(
                sorted_data[static_cast<std::size_t>(uniform_below(rng, sorted_data.size()))]);
        }
    }

    const std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    // One guaranteed-absent value (used as O(1) fallback): just past the end,
    // just before the start, or the first interior gap, in that order.
    std::uint64_t fallback_missing = 0;
    bool have_fallback = false;
    if (!sorted_data.empty()) {
        if (sorted_data.back() != kMax) {
            fallback_missing = sorted_data.back() + 1;
            have_fallback = true;
        } else if (sorted_data.front() != 0) {
            fallback_missing = sorted_data.front() - 1;
            have_fallback = true;
        } else {
            for (std::size_t i = 0; i + 1 < sorted_data.size(); ++i) {
                if (sorted_data[i + 1] > sorted_data[i] + 1) {
                    fallback_missing = sorted_data[i] + 1;
                    have_fallback = true;
                    break;
                }
            }
        }
    }
    for (std::size_t i = 0; i < per_kind; ++i) {
        std::uint64_t cand = 0;
        bool found = false;
        for (int attempt = 0; attempt < 64 && !found; ++attempt) {
            if (sorted_data.empty()) {
                cand = rng();
                found = true;
                break;
            }
            const std::size_t idx = static_cast<std::size_t>(
                uniform_below(rng, sorted_data.size()));
            const std::uint64_t base = sorted_data[idx];
            if (attempt % 3 == 0 && idx + 1 < sorted_data.size() &&
                sorted_data[idx + 1] > base + 1 && base != kMax) {
                // Uniform inside the open gap (base, next).
                const std::uint64_t gap = sorted_data[idx + 1] - base - 1; // >= 1
                cand = base + 1 + uniform_below(rng, gap);
            } else if (attempt % 3 == 1 && base < kMax) {
                cand = base + 1 + uniform_below(rng, 1024);
                if (cand < base) { // wrapped past UINT64_MAX
                    cand = kMax;
                }
            } else {
                const std::uint64_t lo_v = sorted_data.front();
                const std::uint64_t hi_v = sorted_data.back();
                if (hi_v == lo_v) {
                    cand = (lo_v == kMax) ? (lo_v - 1) : uniform_below(rng, 1024);
                } else if (hi_v - lo_v == kMax) {
                    cand = rng(); // full uint64 range: avoid span overflow
                } else {
                    cand = lo_v + uniform_below(rng, hi_v - lo_v + 1);
                }
            }
            found = !contains(sorted_data, cand);
        }
        if (!found) {
            cand = have_fallback ? fallback_missing : 0;
        }
        out.missing.push_back(cand);
    }
    return out;
}

namespace {

Keys make_uniform(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    Keys keys;
    keys.reserve(n);
    const std::uint64_t span = 4 * static_cast<std::uint64_t>(n) + 16;
    for (std::size_t i = 0; i < n; ++i) {
        keys.push_back(uniform_below(rng, span));
    }
    return sorted_unique(std::move(keys));
}

Keys make_sequential(std::size_t n) {
    Keys keys;
    keys.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        keys.push_back(2 * static_cast<std::uint64_t>(i));
    }
    return keys;
}

Keys make_gapped(std::size_t n) {
    Keys keys;
    keys.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        keys.push_back(1009 * static_cast<std::uint64_t>(i) + (i % 13));
    }
    return keys;
}

Keys make_clustered(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    Keys keys;
    keys.reserve(n);
    const std::size_t clusters = 20;
    const double spacing = 100000.0;
    const double sigma = spacing / 8.0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t c = static_cast<std::size_t>(uniform_below(rng, clusters));
        const double center = static_cast<double>(c) * spacing;
        const double v = center + sigma * gaussian(rng);
        keys.push_back(v <= 0.0 ? 0 : static_cast<std::uint64_t>(v));
    }
    return sorted_unique(std::move(keys));
}

Keys make_zipf(std::size_t n, std::uint64_t seed) {
    // Books-like: strictly increasing keys whose *gaps* are heavy-tailed
    // (Pareto/Zipf flavour). Cumulative gaps keep all n keys unique, unlike
    // i.i.d. Zipf draws which collapse onto a few hundred distinct values.
    std::mt19937_64 rng(seed);
    Keys keys;
    keys.reserve(n);
    std::uint64_t cur = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double u = uniform_double(rng); // [0,1)
        double gap = std::pow(1.0 - u, -1.0 / 1.5) - 1.0; // Pareto(alpha=1.5)
        if (gap > 1e9) {
            gap = 1e9;
        }
        const std::uint64_t step = 1 + static_cast<std::uint64_t>(gap);
        if (i > 0) {
            if (cur > std::numeric_limits<std::uint64_t>::max() - step) {
                break;
            }
            cur += step;
        }
        keys.push_back(cur);
    }
    return keys; // already strictly increasing
}

} // namespace

std::vector<std::pair<std::string, Keys>> make_synthetic_datasets(std::size_t n, std::uint64_t seed) {
    return {
        {"synthetic_uniform", make_uniform(n, seed)},
        {"synthetic_sequential", make_sequential(n)},
        {"synthetic_gapped", make_gapped(n)},
        {"synthetic_clustered", make_clustered(n, seed + 1000)},
        {"synthetic_zipf", make_zipf(n, seed + 2000)},
    };
}

} // namespace epsdelta
