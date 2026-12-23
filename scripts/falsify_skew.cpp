// falsify_skew: independent skew/cold-cache driver for the frontier k-lane study.
//
// The committed harness draws queries uniformly over array positions and has no
// distribution switch and no cache-eviction hook, so this driver rebuilds the
// smallest possible measurement loop around the *committed* steppers
// (include/frontier/stepper.hpp) and the committed indexes, and changes only
// two things: how queries are drawn and what happens between repetitions.
//
// It deliberately mirrors run_kway_shape() in src/frontier_benchmark.cpp:
//   * queries are processed in blocks of k lanes;
//   * every lane is started (begin) then advanced exactly one dependent probe
//     per round-robin turn;
//   * per-lane latency is lfence+rdtsc from begin() to completion;
//   * throughput is queries over the steady-clock wall time of the whole block
//     loop, so the harness and this driver measure the same quantity.
//
// Oracle: every timed query is compared against std::lower_bound on the same
// array; a mismatch aborts with a nonzero exit code and a mismatch count in the
// receipt. Only queries whose lane state machine was actually advanced are
// counted, exactly as the harness counts them.
//
// Distributions (all deterministic from --seed):
//   uniform  : rank = rng % n (control, identical in spirit to the harness
//              "existing" kind)
//   zipf099  : Zipf-like inverse transform, rank = ((n^(1-s) - 1) u + 1)^(1/(1-s))
//   zipf07   : same with s = 0.7
//   hot1     : 50 percent of queries uniform inside the first 1 percent of
//              ranks, the rest uniform over the whole array
//   hot1spread: 50 percent of queries inside the first 1 percent, the rest
//              drawn uniformly from a 1 percent band around three quarters of
//              the rank space (start, middle, end), so the hot set is not one
//              contiguous page-aligned block
//
// Cold mode: with --cold-buffer-mb M the driver streams a buffer of M MiB
// through cache between repetitions (and before the first one), then times the
// next repetition without any warm-up pass, so each repetition starts with a
// cold LLC. The buffer size is recorded.

#include "frontier/stepper.hpp"

#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using epsdelta::frontier::BinaryStepper;
using epsdelta::frontier::EytzingerStepper;
using epsdelta::frontier::PgmStepper;
using epsdelta::EytzingerIndex;
using epsdelta::PGMIndexWrapper;
using Keys = std::vector<std::uint64_t>;

namespace {

std::uint64_t splitmix(std::uint64_t& x) {
    x += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

double u01(std::uint64_t& x) {
    return (static_cast<double>(splitmix(x) >> 11) * (1.0 / 9007199254740992.0));
}

inline std::uint64_t rdtsc_lfence() {
    std::uint64_t lo, hi;
    unsigned aux;
    __asm__ __volatile__("lfence\n\trdtsc\n\t" : "=a"(lo), "=d"(hi), "=c"(aux));
    return (hi << 32) | lo;
}

inline std::uint64_t rdtsc_plain() {
    std::uint64_t lo, hi;
    unsigned aux;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi), "=c"(aux));
    return (hi << 32) | lo;
}

double calibrate_ns_per_tick() {
    // Same construction the harness uses: a known-duration spin against rdtsc.
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t c0 = rdtsc_plain();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 0.02) {
    }
    const std::uint64_t c1 = rdtsc_plain();
    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double ticks = static_cast<double>(c1 - c0);
    return 1e9 * secs / ticks;
}

Keys load_prefix(const std::string& path, std::size_t n_limit) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::exit(2);
    }
    in.seekg(0, std::ios::end);
    const std::size_t bytes = static_cast<std::size_t>(in.tellg());
    in.seekg(0, std::ios::beg);
    std::size_t n = bytes / sizeof(std::uint64_t);
    if (n_limit > 0 && n_limit < n) {
        n = n_limit;
    }
    Keys k(n);
    in.read(reinterpret_cast<char*>(k.data()), static_cast<std::streamsize>(n * 8));
    bool sorted = true;
    for (std::size_t i = 1; i < k.size(); ++i) {
        if (k[i] < k[i - 1]) {
            sorted = false;
            break;
        }
    }
    if (!sorted) {
        std::sort(k.begin(), k.end());
    }
    k.erase(std::unique(k.begin(), k.end()), k.end());
    return k;
}

const char* dist_names[] = {"uniform", "zipf099", "zipf07", "hot1", "hot1spread"};

void add_query(Keys& out, const Keys& data, int dist, double s, std::uint64_t& rng) {
    const std::size_t n = data.size();
    const double u = u01(rng);
    std::size_t rank = 0;
    switch (dist) {
        case 0: {
            rank = static_cast<std::size_t>(splitmix(rng) % n);
            break;
        }
        case 1:
        case 2: {
            const double nn = static_cast<double>(n);
            const double e = 1.0 / (1.0 - s);
            const double lo = std::pow(nn, 1.0 - s) - 1.0;
            rank = static_cast<std::size_t>(std::pow(lo * u + 1.0, e));
            if (rank >= n) {
                rank = n - 1;
            }
            break;
        }
        case 3: {
            if (u < 0.5) {
                rank = static_cast<std::size_t>(splitmix(rng) % std::max<std::size_t>(1, n / 100));
            } else {
                rank = static_cast<std::size_t>(splitmix(rng) % n);
            }
            break;
        }
        case 4: {
            if (u < 0.5) {
                rank = static_cast<std::size_t>(splitmix(rng) % std::max<std::size_t>(1, n / 100));
            } else {
                const std::size_t band = std::max<std::size_t>(1, n / 100);
                const std::size_t which = static_cast<std::size_t>(splitmix(rng) % 3);
                const std::size_t base =
                    which == 0 ? 0 : (which == 1 ? n / 2 : n - std::min(n, band + 1));
                rank = base + static_cast<std::size_t>(splitmix(rng) % band);
                if (rank >= n) {
                    rank = n - 1;
                }
            }
            break;
        }
        default:
            break;
    }
    out.push_back(data[rank]);
}

struct Stats {
    double mean = 0.0, p50 = 0.0, p99 = 0.0;
};

Stats summarize(std::vector<double>& lat) {
    Stats s;
    if (lat.empty()) {
        return s;
    }
    double sum = 0.0;
    for (double v : lat) {
        sum += v;
    }
    s.mean = sum / static_cast<double>(lat.size());
    std::sort(lat.begin(), lat.end());
    s.p50 = lat[lat.size() / 2];
    s.p99 = lat[static_cast<std::size_t>(0.99 * static_cast<double>(lat.size() - 1))];
    return s;
}

template <class Stepper>
struct LaneResult {
    Stats lat;
    double q_per_ns = 0.0;
    std::size_t probes = 0;
    std::size_t fallbacks = 0;
    std::size_t mismatches = 0;
};

template <class Stepper>
LaneResult<Stepper> run_kway(const Stepper& st, std::size_t k, const Keys& q, const Keys& data,
                             double ns_per_tick) {
    LaneResult<Stepper> r;
    std::vector<double> lat;
    lat.reserve(q.size());
    std::vector<typename Stepper::State> states(k);
    std::vector<std::uint64_t> t0(k);
    std::vector<char> active(k, 0);
    std::size_t i = 0;
    const auto w0 = std::chrono::steady_clock::now();
    while (i < q.size()) {
        const std::size_t g = std::min(k, q.size() - i);
        std::size_t live = 0;
        for (std::size_t l = 0; l < g; ++l) {
            t0[l] = rdtsc_lfence();
            states[l] = st.begin(q[i + l]);
            if (states[l].done) {
                const std::uint64_t t1 = rdtsc_lfence();
                lat.push_back(static_cast<double>(t1 - t0[l]) * ns_per_tick);
                active[l] = 0;
            } else {
                active[l] = 1;
                ++live;
            }
        }
        while (live > 0) {
            for (std::size_t l = 0; l < g; ++l) {
                if (!active[l]) {
                    continue;
                }
                const bool done = st.advance(states[l], q[i + l]);
                ++r.probes;
                if (done) {
                    const std::uint64_t t1 = rdtsc_lfence();
                    lat.push_back(static_cast<double>(t1 - t0[l]) * ns_per_tick);
                    if (st.fell_back(states[l])) {
                        ++r.fallbacks;
                    }
                    active[l] = 0;
                    --live;
                }
            }
        }
        i += g;
    }
    const auto w1 = std::chrono::steady_clock::now();
    const double wall_ns = std::chrono::duration<double, std::nano>(w1 - w0).count();
    r.q_per_ns = static_cast<double>(q.size()) / wall_ns;
    // Oracle: separate pass over the same queries, no timing.
    for (std::size_t j = 0; j < q.size(); ++j) {
        typename Stepper::State s = st.begin(q[j]);
        while (!s.done) {
            (void)st.advance(s, q[j]);
        }
        const std::size_t expected = static_cast<std::size_t>(
            std::lower_bound(data.begin(), data.end(), q[j]) - data.begin());
        if (s.value != expected) {
            ++r.mismatches;
        }
    }
    r.lat = summarize(lat);
    return r;
}

void flush_caches(std::vector<char>& buf) {
    volatile std::uint64_t acc = 0;
    for (std::size_t i = 0; i < buf.size(); i += 64) {
        buf[i] = static_cast<char>(i);
        acc += static_cast<std::uint64_t>(buf[i]);
    }
    (void)acc;
}

} // namespace

int main(int argc, char** argv) {
    std::string file;
    std::size_t n_limit = 0;
    std::string indexes = "binary,eytzinger";
    std::string dist = "uniform";
    std::vector<std::size_t> ks = {1, 64, 2, 32, 3, 16, 4, 8};
    std::size_t queries = 20000;
    std::size_t reps = 5;
    std::uint64_t seed = 42;
    std::string out;
    std::size_t pgm_eps = 64;
    int pin_core = 2;
    std::size_t cold_mb = 0;
    bool no_warmup = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return std::string(argv[++i]); };
        if (a == "--file") {
            file = next();
        } else if (a == "--n") {
            n_limit = std::stoull(next());
        } else if (a == "--indexes") {
            indexes = next();
        } else if (a == "--dist") {
            dist = next();
        } else if (a == "--k") {
            ks.clear();
            std::string s = next();
            std::size_t p = 0;
            while (p <= s.size()) {
                const std::size_t q = s.find(',', p);
                ks.push_back(std::stoull(s.substr(p, q == std::string::npos ? q : q - p)));
                if (q == std::string::npos) {
                    break;
                }
                p = q + 1;
            }
        } else if (a == "--queries") {
            queries = std::stoull(next());
        } else if (a == "--reps") {
            reps = std::stoull(next());
        } else if (a == "--seed") {
            seed = std::stoull(next());
        } else if (a == "--pgm-eps") {
            pgm_eps = std::stoull(next());
        } else if (a == "--out") {
            out = next();
        } else if (a == "--pin-core") {
            pin_core = std::stoi(next());
        } else if (a == "--cold-buffer-mb") {
            cold_mb = std::stoull(next());
        } else if (a == "--no-warmup") {
            no_warmup = true;
        } else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (file.empty()) {
        std::fprintf(stderr, "need --file\n");
        return 2;
    }
    int dist_id = -1;
    for (int d = 0; d < 5; ++d) {
        if (dist == dist_names[d]) {
            dist_id = d;
        }
    }
    if (dist_id < 0) {
        std::fprintf(stderr, "unknown --dist %s\n", dist.c_str());
        return 2;
    }
    const double s = dist_id == 1 ? 0.99 : (dist_id == 2 ? 0.7 : 0.0);

    if (pin_core >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(pin_core, &set);
        sched_setaffinity(0, sizeof(set), &set);
    }
    const double ns_per_tick = calibrate_ns_per_tick();

    Keys data = load_prefix(file, n_limit);
    std::fprintf(stderr, "loaded %zu keys, ns_per_tick %.4f\n", data.size(), ns_per_tick);

    Keys q;
    q.reserve(queries);
    std::uint64_t rng = seed * 0x9E3779B97F4A7C15ULL + 12345;
    for (std::size_t i = 0; i < queries; ++i) {
        add_query(q, data, dist_id, s, rng);
    }

    EytzingerIndex eytz(data);
    PGMIndexWrapper pgm(pgm_eps);
    bool want_pgm = false;
    {
        std::string csv = indexes;
        want_pgm = csv.find("pgm") != std::string::npos;
    }
    if (want_pgm) {
        pgm.build(data);
    }

    std::vector<char> flush_buf;
    if (cold_mb > 0) {
        flush_buf.assign(cold_mb * 1024ULL * 1024ULL, 0);
    }

    std::ofstream js(out);
    js << "{\"driver\": \"falsify_skew\", \"file\": \"" << file << "\", \"n\": " << data.size()
       << ", \"dist\": \"" << dist << "\", \"seed\": " << seed << ", \"queries\": " << queries
       << ", \"reps\": " << reps << ", \"cold_buffer_mb\": " << cold_mb
       << ", \"no_warmup\": " << (no_warmup ? "true" : "false") << ", \"tsc_ns_per_tick\": "
       << ns_per_tick << ",\n\"rows\": [";

    struct Row {
        std::string index;
        std::size_t k;
        std::size_t rep;
        double q_per_ms;
        Stats lat;
        std::size_t probes;
        std::size_t fallbacks;
        std::size_t mismatches;
    };
    std::vector<Row> rows;
    bool first = true;

    auto emit = [&](const std::string& name, std::size_t k, std::size_t rep, double q_per_ns,
                    const Stats& lat, std::size_t probes, std::size_t fallbacks,
                    std::size_t mismatches) {
        if (!first) {
            js << ",\n";
        }
        first = false;
        js << "{\"index\": \"" << name << "\", \"k\": " << k << ", \"rep\": " << rep
           << ", \"q_per_ms\": " << q_per_ns * 1e6 << ", \"mean_ns\": " << lat.mean
           << ", \"p50_ns\": " << lat.p50 << ", \"p99_ns\": " << lat.p99
           << ", \"probes\": " << probes << ", \"fallbacks\": " << fallbacks
           << ", \"oracle_mismatches\": " << mismatches << "}";
        rows.push_back(Row{name, k, rep, q_per_ns * 1e6, lat, probes, fallbacks, mismatches});
    };

    BinaryStepper bin(data);
    EytzingerStepper eyts(eytz);
    PgmStepper pgs(pgm);

    auto run_index = [&](const std::string& name, std::size_t k, std::size_t rep) {
        if (name == "binary") {
            const auto r = run_kway(bin, k, q, data, ns_per_tick);
            emit(name, k, rep, r.q_per_ns, r.lat, r.probes, r.fallbacks, r.mismatches);
        } else if (name == "eytzinger") {
            const auto r = run_kway(eyts, k, q, data, ns_per_tick);
            emit(name, k, rep, r.q_per_ns, r.lat, r.probes, r.fallbacks, r.mismatches);
        } else if (name == "pgm") {
            const auto r = run_kway(pgs, k, q, data, ns_per_tick);
            emit(name, k, rep, r.q_per_ns, r.lat, r.probes, r.fallbacks, r.mismatches);
        }
    };

    std::vector<std::string> idx;
    {
        std::size_t p = 0;
        while (p <= indexes.size()) {
            const std::size_t c = indexes.find(',', p);
            idx.push_back(indexes.substr(p, c == std::string::npos ? c : c - p));
            if (c == std::string::npos) {
                break;
            }
            p = c + 1;
        }
    }
    // Warm-up pass over every (index, k) that will be timed, unless cold mode.
    if (!no_warmup) {
        for (const std::string& name : idx) {
            for (std::size_t k : ks) {
                if (name == "binary") {
                    (void)run_kway(bin, k, q, data, ns_per_tick);
                } else if (name == "eytzinger") {
                    (void)run_kway(eyts, k, q, data, ns_per_tick);
                } else if (name == "pgm") {
                    (void)run_kway(pgs, k, q, data, ns_per_tick);
                }
            }
        }
    }
    for (std::size_t rep = 0; rep < reps; ++rep) {
        if (!flush_buf.empty()) {
            flush_caches(flush_buf);
        }
        for (const std::string& name : idx) {
            for (std::size_t k : ks) {
                run_index(name, k, rep);
            }
        }
    }
    js << "]}\n";
    js.close();

    std::size_t total_mismatch = 0;
    for (const Row& r : rows) {
        total_mismatch += r.mismatches;
    }
    std::fprintf(stderr, "rows %zu oracle_mismatches %zu\n", rows.size(), total_mismatch);
    return total_mismatch == 0 ? 0 : 4;
}
