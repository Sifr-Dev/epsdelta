// Self-test for the frontier harness: Eytzinger layout, every stepper, and
// the k-way state machine must agree with std::lower_bound on adversarial and
// random inputs before any measurement is trusted.
//
// Exits non-zero on the first FAIL; prints a one-line summary per dataset.
#include "frontier/eytzinger.hpp"
#include "frontier/stepper.hpp"
#include "index_factory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace epsdelta;
using namespace epsdelta::frontier;

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

template <class Stepper>
void check_stepper(const Stepper& st, const std::vector<std::uint64_t>& data,
                   const std::vector<std::uint64_t>& queries, const std::string& tag) {
    std::size_t bad = 0;
    for (std::uint64_t q : queries) {
        const std::size_t want = static_cast<std::size_t>(
            std::lower_bound(data.begin(), data.end(), q) - data.begin());
        typename Stepper::State s = st.begin(q);
        std::size_t steps = 0;
        while (!s.done) {
            (void)st.advance(s, q);
            if (++steps > 4096) {
                break;
            }
        }
        if (s.value != want) {
            if (bad == 0) {
                std::printf("  %s: first mismatch key=%llu got=%zu want=%zu\n", tag.c_str(),
                            static_cast<unsigned long long>(q), s.value, want);
            }
            ++bad;
        }
    }
    check(bad == 0, tag + " stepper matches std::lower_bound");
}

// k-way engine: every lane's result must match too (the engine is what the
// harness measures, so its bookkeeping gets its own check).
template <class Stepper>
void check_kway_results(const Stepper& st, const std::vector<std::uint64_t>& data,
                        const std::vector<std::uint64_t>& queries, std::size_t k,
                        const std::string& tag) {
    std::size_t bad = 0;
    std::vector<typename Stepper::State> states(k);
    std::vector<char> active(k, 0);
    std::size_t i = 0;
    while (i < queries.size()) {
        const std::size_t g = std::min(k, queries.size() - i);
        std::size_t live = 0;
        for (std::size_t l = 0; l < g; ++l) {
            states[l] = st.begin(queries[i + l]);
            active[l] = states[l].done ? 0 : 1;
            live += active[l];
        }
        while (live > 0) {
            for (std::size_t l = 0; l < g; ++l) {
                if (!active[l]) {
                    continue;
                }
                if (st.advance(states[l], queries[i + l])) {
                    active[l] = 0;
                    --live;
                }
            }
        }
        for (std::size_t l = 0; l < g; ++l) {
            const std::size_t want = static_cast<std::size_t>(
                std::lower_bound(data.begin(), data.end(), queries[i + l]) - data.begin());
            if (states[l].value != want) {
                ++bad;
            }
        }
        i += g;
    }
    check(bad == 0, tag + " k-way engine matches std::lower_bound (k=" + std::to_string(k) + ")");
}

std::vector<std::uint64_t> make_random(std::size_t n, std::uint64_t seed, std::uint64_t span) {
    std::vector<std::uint64_t> keys(n);
    std::mt19937_64 rng(seed);
    for (std::size_t i = 0; i < n; ++i) {
        keys[i] = span == 0 ? rng() : rng() % span;
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

void run_case(const std::string& name, std::vector<std::uint64_t> data,
              const std::vector<std::uint64_t>& queries) {
    EytzingerIndex eytz;
    eytz.build(data);
    std::size_t eytz_bad = 0;
    for (std::uint64_t q : queries) {
        const std::size_t want = static_cast<std::size_t>(
            std::lower_bound(data.begin(), data.end(), q) - data.begin());
        if (eytz.lower_bound(q) != want) {
            ++eytz_bad;
        }
    }
    check(eytz_bad == 0, name + " EytzingerIndex matches std::lower_bound");

    check_stepper(BinaryStepper(data), data, queries, name + " binary");
    check_stepper(EytzingerStepper(eytz), data, queries, name + " eytzinger");

    TwoStageRMI rmi(TwoStageRMI::Params{64, LastMileMode::Binary});
    rmi.build(data);
    check_stepper(RmiStepper(rmi), data, queries, name + " rmi");

    TwoStageRMI rmi_lin(TwoStageRMI::Params{64, LastMileMode::Linear});
    rmi_lin.build(data);
    check_stepper(RmiStepper(rmi_lin), data, queries, name + " rmi-linear");

#if EPSDELTA_HAVE_PGM
    PGMIndexWrapper pgm(64);
    pgm.build(data);
    check_stepper(PgmStepper(pgm), data, queries, name + " pgm");
#endif

    check_kway_results(BinaryStepper(data), data, queries, 7, name + " binary");
    check_kway_results(EytzingerStepper(eytz), data, queries, 8, name + " eytzinger");
    check_kway_results(RmiStepper(rmi), data, queries, 5, name + " rmi");
}

} // namespace

int main() {
    run_case("empty", {}, {0, 1, 42, std::numeric_limits<std::uint64_t>::max()});
    run_case("single", {7}, {0, 6, 7, 8, std::numeric_limits<std::uint64_t>::max()});

    std::vector<std::uint64_t> edges{0, 0, 1, 2, 2, 2, 3,
                                     std::numeric_limits<std::uint64_t>::max() - 1,
                                     std::numeric_limits<std::uint64_t>::max()};
    std::vector<std::uint64_t> edge_queries{0, 1, 2, 3, 4,
                                            std::numeric_limits<std::uint64_t>::max() - 2,
                                            std::numeric_limits<std::uint64_t>::max() - 1,
                                            std::numeric_limits<std::uint64_t>::max()};
    run_case("edges", edges, edge_queries);

    std::vector<std::uint64_t> dup_runs;
    for (int i = 0; i < 500; ++i) {
        dup_runs.push_back(static_cast<std::uint64_t>(i / 7)); // long duplicate runs
    }
    std::vector<std::uint64_t> dup_queries;
    for (std::uint64_t v = 0; v < 80; ++v) {
        dup_queries.push_back(v);
    }
    run_case("dup_runs", dup_runs, dup_queries);

    const std::vector<std::uint64_t> random = make_random(50000, 1234, 1ULL << 32);
    std::vector<std::uint64_t> q_random;
    {
        std::mt19937_64 rng(99);
        for (int i = 0; i < 20000; ++i) {
            q_random.push_back(i % 2 == 0 ? random[rng() % random.size()] : rng() % (1ULL << 32));
        }
    }
    run_case("random_small", random, q_random);

    const std::vector<std::uint64_t> clustered = make_random(200000, 777, 4096);
    std::vector<std::uint64_t> q_clustered;
    for (std::uint64_t v = 0; v < 5000; ++v) {
        q_clustered.push_back(v);
    }
    run_case("random_clustered", clustered, q_clustered);

    if (g_failures == 0) {
        std::printf("PASS frontier_selftest: eytzinger, steppers and k-way engine agree with "
                    "std::lower_bound on all cases\n");
        return 0;
    }
    std::printf("FAILED frontier_selftest: %d check(s) failed\n", g_failures);
    return 1;
}
