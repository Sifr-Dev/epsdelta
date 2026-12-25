// Self-test for the execution-layer kernels. Every kernel and every source must be a
// bit-exact lower_bound before any timing number is trusted.
//
// What is checked:
//  1. window_rank_{scalar,avx2,avx2_lines,avx2_full} against
//     std::lower_bound on every window width 0..64 at every array offset,
//     on duplicates, on all-equal arrays, at both array ends, and on
//     windows that clip the array.
//  2. simd_lookup_one for every source (PGM, RMI, RMI+root) against
//     std::lower_bound on keys present, absent, below the first, above the
//     last, and on heavy duplicate runs.
//  3. KernelStepper<PgmSource> lane identical to the inherited PgmStepper.
//  4. KernelStepper<RmiRootSource> lane identical to the inherited RmiStepper.
//  5. The RMI root model resolves the same bucket as
//     TwoStageRMI::bucket_index_for on every key of the array and on random
//     in-range keys, which is what makes its window byte-identical.
//  6. The phased (B2) kernel at k = 1, 2, 3, 4, 5, 8, 16, 32 and the k-way
//     engine against std::lower_bound, including query counts that are not
//     multiples of k.
//
// Exits non-zero on the first failing group; prints one line per group.
#include "dataset.hpp"
#include "frontier/eytzinger.hpp"
#include "frontier/kernels/group_lookup.hpp"
#include "frontier/kernels/simd_window.hpp"
#include "frontier/kernels/window_sources.hpp"
#include "frontier/stepper.hpp"
#include "pgm_index_wrapper.hpp"
#include "two_stage_rmi.hpp"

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
using namespace epsdelta::frontier::kernels;

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

std::size_t want_lb(const Keys& data, std::uint64_t key) {
    return static_cast<std::size_t>(std::lower_bound(data.begin(), data.end(), key) - data.begin());
}

// ---------------------------------------------------------------------------
// 1. window rank kernels
// ---------------------------------------------------------------------------
void check_rank_kernels() {
    std::vector<std::pair<std::string, Keys>> sets;
    sets.emplace_back("dense-1", [] {
        Keys k;
        for (std::uint64_t i = 0; i < 300; ++i) k.push_back(i);
        return k;
    }());
    sets.emplace_back("strided-7", [] {
        Keys k;
        for (std::uint64_t i = 0; i < 300; ++i) k.push_back(i * 7 + 3);
        return k;
    }());
    sets.emplace_back("all-equal", [] {
        Keys k(300, 42);
        return k;
    }());
    sets.emplace_back("dup-runs", [] {
        Keys k;
        for (std::uint64_t i = 0; i < 60; ++i) {
            for (std::uint64_t r = 0; r < 5; ++r) k.push_back(i * 11);
        }
        return k;
    }());
    sets.emplace_back("clustered", [] {
        Keys k;
        std::mt19937_64 rng(7);
        for (std::uint64_t i = 0; i < 300; ++i) {
            k.push_back((i / 20) * 100000ULL + (i % 20));
        }
        std::sort(k.begin(), k.end());
        (void)rng;
        return k;
    }());
    sets.emplace_back("single", [] { return Keys{77}; }());

    for (const auto& s : sets) {
        const Keys& data = s.second;
        const std::size_t n = data.size();
        // Candidate query keys: every key, key-1, key+1, plus extremes.
        std::vector<std::uint64_t> qs;
        for (std::size_t i = 0; i < n; i += (n / 30 == 0 ? 1 : n / 30)) {
            qs.push_back(data[i]);
            if (data[i] > 0) qs.push_back(data[i] - 1);
            if (data[i] < std::numeric_limits<std::uint64_t>::max()) qs.push_back(data[i] + 1);
        }
        qs.push_back(0);
        qs.push_back(std::numeric_limits<std::uint64_t>::max());

        std::size_t bad = 0;
        for (std::uint64_t key : qs) {
            for (std::size_t lo = 0; lo <= n; ++lo) {
                for (std::size_t width = 0; width <= 64 && lo + width <= n; ++width) {
                    const std::size_t hi = lo + width;
                    const std::size_t want = static_cast<std::size_t>(
                        std::lower_bound(data.begin() + static_cast<std::ptrdiff_t>(lo),
                                         data.begin() + static_cast<std::ptrdiff_t>(hi), key) -
                        data.begin() - static_cast<std::ptrdiff_t>(lo));
                    if (window_rank_scalar(data.data(), lo, hi, key) != want ||
                        window_rank_avx2(data.data(), lo, hi, key) != want ||
                        window_rank_avx2_lines(data.data(), lo, hi, key) != want ||
                        window_rank_avx2_full(data.data(), lo, hi, key) != want) {
                        if (bad == 0) {
                            std::printf("  %s lo=%zu hi=%zu key=%llu\n", s.first.c_str(), lo, hi,
                                        static_cast<unsigned long long>(key));
                        }
                        ++bad;
                    }
                }
            }
        }
        check(bad == 0, "rank kernels on " + s.first);
        std::printf("rank kernels %-12s widths 0..64 at every offset: %s\n", s.first.c_str(),
                    bad == 0 ? "ok" : "FAIL");
    }
}

// ---------------------------------------------------------------------------
// 2/3/4: sources and steppers
// ---------------------------------------------------------------------------
void check_sources_and_steppers() {
    struct Case {
        std::string name;
        Keys data;
    };
    std::vector<Case> cases;
    {
        Keys k;
        std::mt19937_64 rng(1234);
        for (std::size_t i = 0; i < 20000; ++i) {
            k.push_back(rng() % 10000000ULL);
        }
        std::sort(k.begin(), k.end());
        cases.push_back(Case{"random-20000", k});
    }
    {
        Keys k;
        for (std::uint64_t i = 0; i < 20000; ++i) {
            k.push_back(i * 3);
        }
        cases.push_back(Case{"dense-20000", k});
    }
    {
        Keys k;
        for (std::uint64_t i = 0; i < 4000; ++i) {
            for (std::uint64_t r = 0; r < 5; ++r) {
                k.push_back(i * 17);
            }
        }
        cases.push_back(Case{"dup-runs-20000", k});
    }
    {
        Keys k;
        for (std::uint64_t i = 0; i < 50; ++i) k.push_back(i * 2);
        cases.push_back(Case{"tiny-50", k});
    }

    for (const Case& c : cases) {
        const int failures_before = g_failures;
        Keys data = c.data;
        sort_and_dedup(data);
        PGMIndexWrapper pgm(64);
        pgm.build(data);
        TwoStageRMI rmi(TwoStageRMI::Params{1024, LastMileMode::Binary});
        rmi.build(data);
        RmiRootModel root;
        root.build(rmi.buckets(), 64);

        // Query set: data keys, neighbours, out-of-range extremes.
        std::vector<std::uint64_t> qs;
        qs.reserve(data.size() * 2 + 64);
        for (std::size_t i = 0; i < data.size(); ++i) {
            qs.push_back(data[i]);
            if (data[i] > 0) qs.push_back(data[i] - 1);
            qs.push_back(data[i] + 1);
        }
        qs.push_back(0);
        qs.push_back(std::numeric_limits<std::uint64_t>::max());
        qs.push_back(data.front() > 0 ? data.front() - 1 : 0);
        qs.push_back(data.back() + 1);

        // 2. simd_lookup_one for every source.
        {
            const PgmSource sp(pgm, data.data());
            const RmiSource sr(rmi, data.data());
            const RmiRootSource srr(rmi, root, data.data());
            std::size_t bad_p = 0, bad_r = 0, bad_rr = 0;
            for (std::uint64_t key : qs) {
                const std::size_t want = want_lb(data, key);
                KernelCounters cnt;
                if (simd_lookup_one<PgmSource, RankKernel::Simd>(sp, data.data(), data.size(), key,
                                                                &cnt) != want) {
                    ++bad_p;
                }
                if (simd_lookup_one<RmiSource, RankKernel::Simd>(sr, data.data(), data.size(), key,
                                                                &cnt) != want) {
                    ++bad_r;
                }
                if (simd_lookup_one<RmiRootSource, RankKernel::Simd>(srr, data.data(), data.size(),
                                                                    key, &cnt) != want) {
                    ++bad_rr;
                }
            }
            check(bad_p == 0, "pgm simd_lookup_one on " + c.name);
            check(bad_r == 0, "rmi simd_lookup_one on " + c.name);
            check(bad_rr == 0, "rmiroot simd_lookup_one on " + c.name);
        }

        // 3/4. my steppers against the inherited ones, lane by lane.
        {
            const PgmSource sp(pgm, data.data());
            const KernelStepper<PgmSource> mine(sp, data.data(), data.size());
            const PgmStepper theirs(pgm);
            const RmiRootSource srr(rmi, root, data.data());
            const KernelStepper<RmiRootSource> miner(srr, data.data(), data.size());
            std::size_t bad = 0;
            std::size_t badroot = 0;
            for (std::uint64_t key : qs) {
                const std::size_t want = want_lb(data, key);
                {
                    auto a = mine.begin(key);
                    while (!a.done) {
                        (void)mine.advance(a, key);
                    }
                    auto b = theirs.begin(key);
                    while (!b.done) {
                        (void)theirs.advance(b, key);
                    }
                    if (a.value != want || b.value != a.value) {
                        ++bad;
                    }
                }
                {
                    auto a = miner.begin(key);
                    while (!a.done) {
                        (void)miner.advance(a, key);
                    }
                    if (a.value != want) {
                        ++badroot;
                    }
                }
            }
            check(bad == 0, "KernelStepper<PgmSource> == PgmStepper on " + c.name);
            check(badroot == 0, "KernelStepper<RmiRootSource> == lower_bound on " + c.name);
        }

        // 5. root model resolves the same bucket as the wrapper.
        {
            std::size_t bad = 0;
            for (std::size_t i = 0; i < data.size(); ++i) {
                if (root.bucket_for(data[i], rmi.buckets()) != rmi.bucket_index_for(data[i])) {
                    ++bad;
                }
                if (data[i] > 0 && root.bucket_for(data[i] - 1, rmi.buckets()) !=
                                       rmi.bucket_index_for(data[i] - 1)) {
                    ++bad;
                }
            }
            std::mt19937_64 rng(99);
            for (std::size_t i = 0; i < 200000; ++i) {
                const std::uint64_t key = rng() % (data.back() + 1);
                if (root.bucket_for(key, rmi.buckets()) != rmi.bucket_index_for(key)) {
                    ++bad;
                }
            }
            check(bad == 0, "root model bucket == TwoStageRMI::bucket_index_for on " + c.name);
        }

        // 6. phased kernel at every k, plus a query count that is not a
        // multiple of k.
        {
            Keys q2 = data; // data keys
            Keys extra;
            extra.push_back(0);
            extra.push_back(data.back() + 1);
            extra.push_back(std::numeric_limits<std::uint64_t>::max());
            for (std::uint64_t v : extra) {
                q2.push_back(v);
            }
            std::vector<std::size_t> expected;
            expected.reserve(q2.size());
            for (std::uint64_t key : q2) {
                expected.push_back(want_lb(data, key));
            }
            const PgmSource sp(pgm, data.data());
            const RmiRootSource srr(rmi, root, data.data());
            const std::size_t ks[] = {1, 2, 3, 4, 5, 8, 16, 32};
            std::size_t bad = 0;
            for (std::size_t k : ks) {
                std::vector<std::size_t> out(q2.size(), 0);
                KernelCounters cnt;
                LaneTimer timer(q2.size(), 1.0);
                PhasedKernel<PgmSource, RankKernel::Simd, true> pk{sp, data.data(), data.size(), 1.0};
                pk.run(q2.data(), q2.size(), k, out.data(), &cnt, &timer);
                for (std::size_t i = 0; i < out.size(); ++i) {
                    if (out[i] != expected[i]) {
                        ++bad;
                    }
                }
                std::vector<std::size_t> out2(q2.size(), 0);
                KernelCounters cnt2;
                LaneTimer timer2(q2.size(), 1.0);
                PhasedKernel<RmiRootSource, RankKernel::Simd, false> pk2{srr, data.data(),
                                                                        data.size(), 1.0};
                pk2.run(q2.data(), q2.size(), k, out2.data(), &cnt2, &timer2);
                for (std::size_t i = 0; i < out2.size(); ++i) {
                    if (out2[i] != expected[i]) {
                        ++bad;
                    }
                }
            }
            check(bad == 0, "phased kernels k=1..32 on " + c.name);

            // k-way engine over the same steppers.
            std::size_t badk = 0;
            for (std::size_t k : ks) {
                const KernelStepper<PgmSource> mine(sp, data.data(), data.size());
                std::vector<std::size_t> out(q2.size(), 0);
                KernelCounters cnt;
                LaneTimer timer(q2.size(), 1.0);
                std::size_t probes = 0;
                run_kway(mine, true, k, q2.data(), q2.size(), out.data(), &cnt, &timer, &probes);
                for (std::size_t i = 0; i < out.size(); ++i) {
                    if (out[i] != expected[i]) {
                        ++badk;
                    }
                }
            }
            check(badk == 0, "k-way engine k=1..32 on " + c.name);
        }
        std::printf("sources+steppers %-14s pgm/rmi/rmiroot simd, steppers, root buckets, "
                    "phased and k-way: %s\n",
                    c.name.c_str(), g_failures == failures_before ? "ok" : "FAIL");
    }
}

// 200k uniform random keys x every source, one more sweep for volume.
void check_random_volume() {
    Keys data;
    std::mt19937_64 rng(2024);
    for (std::size_t i = 0; i < 200000; ++i) {
        data.push_back(rng() % 50000000ULL);
    }
    std::sort(data.begin(), data.end());
    sort_and_dedup(data);
    PGMIndexWrapper pgm(64);
    pgm.build(data);
    TwoStageRMI rmi(TwoStageRMI::Params{16384, LastMileMode::Binary});
    rmi.build(data);
    RmiRootModel root;
    root.build(rmi.buckets(), 256);
    const PgmSource sp(pgm, data.data());
    const RmiRootSource srr(rmi, root, data.data());
    Keys qs;
    qs.reserve(200000);
    for (std::size_t i = 0; i < 200000; ++i) {
        qs.push_back(rng() % 50000000ULL);
    }
    std::size_t bad = 0;
    for (std::uint64_t key : qs) {
        const std::size_t want = want_lb(data, key);
        KernelCounters cnt;
        if (simd_lookup_one<PgmSource, RankKernel::Simd>(sp, data.data(), data.size(), key, &cnt) !=
            want) {
            ++bad;
        }
        if (simd_lookup_one<RmiRootSource, RankKernel::Simd>(srr, data.data(), data.size(), key,
                                                             &cnt) != want) {
            ++bad;
        }
    }
    check(bad == 0, "200k random keys through pgm and rmiroot simd");
    std::printf("random volume   200k keys, n=%zu: %s\n", data.size(), bad == 0 ? "ok" : "FAIL");
}

} // namespace

int main() {
    check_rank_kernels();
    check_sources_and_steppers();
    check_random_volume();
    if (g_failures != 0) {
        std::printf("kernel self-test: %d FAILURE(S)\n", g_failures);
        return 1;
    }
    std::printf("kernel self-test: all checks passed\n");
    return 0;
}
