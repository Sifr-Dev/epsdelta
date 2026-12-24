// epsdelta fence experiment: RMI stage split (model stage vs window search).
//
// Builds TwoStageRMI with the paper's parameters (B=16384, binary last mile),
// verifies every query against std::lower_bound, then times each query with
// either lfence+rdtsc or plain rdtsc while splitting the latency into
//   stage 1: plan() (bucket search + model prediction + window bounds)
//   stage 2: bounded window search + neighbour verification (rescue counted)
// Two views are recorded per timer shape:
//   split   : t0 -> plan -> t1 -> window -> t2, so the parts sum to the query
//   alone   : model-only and window-only loops, each with its own timer pair
//
// Usage: epsdelta_rmi_stages --file fb_200M_uint64.bin --queries 100000
//            --seed 42 --rmi-buckets 16384 --out stages.json
#include "dataset.hpp"
#include "two_stage_rmi.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace epsdelta;

#if defined(__x86_64__) || defined(__i386__)
inline bool x86_timers() { return true; }
inline std::uint64_t read_lfence_rdtsc() {
    std::uint32_t lo, hi;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
}
inline std::uint64_t read_plain_rdtsc() {
    std::uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
}
#else
inline bool x86_timers() { return false; }
inline std::uint64_t read_lfence_rdtsc() {
    return static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
}
inline std::uint64_t read_plain_rdtsc() { return read_lfence_rdtsc(); }
#endif

volatile std::size_t g_sink = 0;

template <bool Lfence>
inline std::uint64_t timer_read() {
    return Lfence ? read_lfence_rdtsc() : read_plain_rdtsc();
}

struct Calib {
    bool x86 = false;
    double ns_per_tick = 1.0;
    double tsc_ghz = 0.0;
    double null_lfence_ns = 0.0;
    double null_plain_ns = 0.0;
};

Calib calibrate() {
    Calib c;
    c.x86 = x86_timers();
    const auto w0 = std::chrono::steady_clock::now();
    const std::uint64_t t0 = read_lfence_rdtsc();
    while (std::chrono::steady_clock::now() - w0 < std::chrono::milliseconds(250)) {
    }
    const std::uint64_t t1 = read_lfence_rdtsc();
    const auto w1 = std::chrono::steady_clock::now();
    const double wall_ns = std::chrono::duration<double, std::nano>(w1 - w0).count();
    const double ticks = static_cast<double>(t1 - t0);
    if (ticks <= 0.0 || wall_ns <= 0.0) {
        throw std::runtime_error("timer calibration failed");
    }
    c.ns_per_tick = wall_ns / ticks;
    if (c.x86) c.tsc_ghz = 1.0 / c.ns_per_tick;
    const std::size_t n = 1000000;
    {
        std::uint64_t sink = 0;
        const auto a0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t a = read_lfence_rdtsc();
            const std::uint64_t b = read_lfence_rdtsc();
            sink += b - a;
        }
        const auto a1 = std::chrono::steady_clock::now();
        g_sink = static_cast<std::size_t>(sink);
        c.null_lfence_ns = std::chrono::duration<double, std::nano>(a1 - a0).count() /
                           static_cast<double>(n);
    }
    {
        std::uint64_t sink = 0;
        const auto a0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint64_t a = read_plain_rdtsc();
            const std::uint64_t b = read_plain_rdtsc();
            sink += b - a;
        }
        const auto a1 = std::chrono::steady_clock::now();
        g_sink = static_cast<std::size_t>(sink);
        c.null_plain_ns = std::chrono::duration<double, std::nano>(a1 - a0).count() /
                          static_cast<double>(n);
    }
    return c;
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return std::nan("");
    std::sort(v.begin(), v.end());
    const double idx = p * static_cast<double>(v.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(idx));
    const std::size_t hi = static_cast<std::size_t>(std::ceil(idx));
    if (lo == hi) return v[lo];
    return v[lo] + (v[hi] - v[lo]) * (idx - static_cast<double>(lo));
}

double mean_of(const std::vector<double>& v) {
    double s = 0.0;
    for (double x : v) s += x;
    return v.empty() ? 0.0 : s / static_cast<double>(v.size());
}

// Stage-2 window search + neighbour verification, exactly as TwoStageRMI.
std::size_t window_lookup(const TwoStageRMI& rmi, const TwoStageRMI::Plan& p,
                          std::uint64_t key, bool* fell_back) {
    const std::vector<std::uint64_t>& data = rmi.data();
    const std::size_t n = data.size();
    const std::size_t cand = static_cast<std::size_t>(
        std::lower_bound(data.begin() + static_cast<std::ptrdiff_t>(p.lo),
                         data.begin() + static_cast<std::ptrdiff_t>(p.hi), key) -
        data.begin());
    const bool left_ok = (cand == 0 || data[cand - 1] < key);
    const bool right_ok = (cand == n || data[cand] >= key);
    if (left_ok && right_ok) {
        return cand;
    }
    if (fell_back != nullptr) *fell_back = true;
    return static_cast<std::size_t>(
        std::lower_bound(data.begin(), data.end(), key) - data.begin());
}

struct SplitStats {
    double model_p50 = 0, model_p95 = 0, model_p99 = 0, model_mean = 0;
    double window_p50 = 0, window_p95 = 0, window_p99 = 0, window_mean = 0;
    double total_p50 = 0, total_p95 = 0, total_p99 = 0, total_mean = 0;
    double model_only_p50 = 0, model_only_mean = 0;
    double window_only_p50 = 0, window_only_mean = 0;
    std::size_t fallbacks = 0;
};

template <bool Lfence>
SplitStats measure_split(const TwoStageRMI& rmi, const Keys& queries, double ns_per_tick) {
    SplitStats s;
    const std::size_t nq = queries.size();
    std::vector<double> model(nq), window(nq), total(nq);
    std::size_t sink = 0;
    const std::size_t n = rmi.data().size();
    for (std::size_t i = 0; i < nq; ++i) {
        const std::uint64_t key = queries[i];
        const std::uint64_t t0 = timer_read<Lfence>();
        const TwoStageRMI::Plan p = rmi.plan(key);
        const std::uint64_t t1 = timer_read<Lfence>();
        bool fb = false;
        const std::size_t r = window_lookup(rmi, p, key, &fb);
        const std::uint64_t t2 = timer_read<Lfence>();
        if (fb) ++s.fallbacks;
        if (r > n) sink += 1;
        sink += r;
        model[i] = static_cast<double>(t1 - t0) * ns_per_tick;
        window[i] = static_cast<double>(t2 - t1) * ns_per_tick;
        total[i] = static_cast<double>(t2 - t0) * ns_per_tick;
    }
    g_sink = sink;

    std::vector<double> mo(nq), wo(nq);
    std::vector<TwoStageRMI::Plan> plans(nq);
    for (std::size_t i = 0; i < nq; ++i) plans[i] = rmi.plan(queries[i]);
    for (std::size_t i = 0; i < nq; ++i) {
        const std::uint64_t t0 = timer_read<Lfence>();
        const TwoStageRMI::Plan p = rmi.plan(queries[i]);
        const std::uint64_t t1 = timer_read<Lfence>();
        if (p.lo > n) sink += 1;
        mo[i] = static_cast<double>(t1 - t0) * ns_per_tick;
    }
    for (std::size_t i = 0; i < nq; ++i) {
        const std::uint64_t t0 = timer_read<Lfence>();
        const std::size_t r = window_lookup(rmi, plans[i], queries[i], nullptr);
        const std::uint64_t t1 = timer_read<Lfence>();
        if (r > n) sink += 1;
        wo[i] = static_cast<double>(t1 - t0) * ns_per_tick;
    }
    g_sink = g_sink + sink;

    s.model_p50 = percentile(model, 0.50);
    s.model_p95 = percentile(model, 0.95);
    s.model_p99 = percentile(model, 0.99);
    s.model_mean = mean_of(model);
    s.window_p50 = percentile(window, 0.50);
    s.window_p95 = percentile(window, 0.95);
    s.window_p99 = percentile(window, 0.99);
    s.window_mean = mean_of(window);
    s.total_p50 = percentile(total, 0.50);
    s.total_p95 = percentile(total, 0.95);
    s.total_p99 = percentile(total, 0.99);
    s.total_mean = mean_of(total);
    s.model_only_p50 = percentile(mo, 0.50);
    s.model_only_mean = mean_of(mo);
    s.window_only_p50 = percentile(wo, 0.50);
    s.window_only_mean = mean_of(wo);
    return s;
}

double parse_num(const std::string& s) { return std::stod(s); }

} // namespace

int main(int argc, char** argv) {
    std::string file;
    std::size_t queries = 100000;
    std::uint64_t seed = 42;
    std::size_t buckets = 16384;
    std::string out = "stages.json";
    std::vector<std::string> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= args.size()) throw std::runtime_error("missing value after " + a);
            return args[++i];
        };
        if (a == "--file" || a == "--files") file = next();
        else if (a == "--queries") queries = std::stoull(next());
        else if (a == "--seed") seed = std::stoull(next());
        else if (a == "--rmi-buckets") buckets = std::stoull(next());
        else if (a == "--out") out = next();
        else if (!a.starts_with("-")) file = a;
        else throw std::runtime_error("unknown argument: " + a);
    }
    if (file.empty()) throw std::runtime_error("no input file");
    try {
        const Calib calib = calibrate();
        Keys data = load_binary_u64(file);
        sort_and_dedup(data);
        const QuerySets qs = generate_queries(data, queries, seed);
        TwoStageRMI rmi(TwoStageRMI::Params{buckets, LastMileMode::Binary});
        rmi.build(data);

        std::size_t mismatches = 0;
        for (std::uint64_t q : qs.existing) {
            const std::size_t expect = static_cast<std::size_t>(
                std::lower_bound(data.begin(), data.end(), q) - data.begin());
            if (rmi.lower_bound(q) != expect) ++mismatches;
        }
        if (mismatches > 0) {
            throw std::runtime_error("oracle mismatch: " + std::to_string(mismatches));
        }
        // Warmup pass over the same query set.
        {
            std::size_t sink = 0;
            for (std::uint64_t q : qs.existing) sink += rmi.lower_bound(q);
            g_sink = sink;
        }
        std::size_t width_sum = 0;
        for (std::uint64_t q : qs.existing) {
            const TwoStageRMI::Plan p = rmi.plan(q);
            width_sum += p.hi - p.lo;
        }
        const double width_mean = static_cast<double>(width_sum) /
                                  static_cast<double>(qs.existing.size());

        const SplitStats lf = measure_split<true>(rmi, qs.existing, calib.ns_per_tick);
        const SplitStats pl = measure_split<false>(rmi, qs.existing, calib.ns_per_tick);

        std::ofstream o(out, std::ios::trunc);
        o.precision(10);
        o << "{\n";
        o << "  \"tool\": \"epsdelta_rmi_stages\",\n";
        o << "  \"dataset\": \"" << file << "\",\n";
        o << "  \"n\": " << data.size() << ",\n";
        o << "  \"queries\": " << queries << ",\n";
        o << "  \"seed\": " << seed << ",\n";
        o << "  \"rmi_buckets\": " << buckets << ",\n";
        o << "  \"oracle_mismatches\": " << mismatches << ",\n";
        o << "  \"mean_window_width\": " << width_mean << ",\n";
        o << "  \"timer\": {\"x86\": " << (calib.x86 ? "true" : "false")
          << ", \"tsc_ghz\": " << calib.tsc_ghz
          << ", \"ns_per_tick\": " << calib.ns_per_tick
          << ", \"null_lfence_ns\": " << calib.null_lfence_ns
          << ", \"null_plain_ns\": " << calib.null_plain_ns << "},\n";
        auto emit = [&](const char* name, const SplitStats& s, bool comma) {
            o << "  \"" << name << "\": {\n";
            o << "    \"model_p50\": " << s.model_p50 << ", \"model_p95\": " << s.model_p95
              << ", \"model_p99\": " << s.model_p99 << ", \"model_mean\": " << s.model_mean << ",\n";
            o << "    \"window_p50\": " << s.window_p50 << ", \"window_p95\": " << s.window_p95
              << ", \"window_p99\": " << s.window_p99 << ", \"window_mean\": " << s.window_mean
              << ",\n";
            o << "    \"total_p50\": " << s.total_p50 << ", \"total_p95\": " << s.total_p95
              << ", \"total_p99\": " << s.total_p99 << ", \"total_mean\": " << s.total_mean
              << ",\n";
            o << "    \"model_only_p50\": " << s.model_only_p50
              << ", \"model_only_mean\": " << s.model_only_mean
              << ", \"window_only_p50\": " << s.window_only_p50
              << ", \"window_only_mean\": " << s.window_only_mean << ",\n";
            o << "    \"fallbacks\": " << s.fallbacks << "\n";
            o << "  }" << (comma ? "," : "") << "\n";
        };
        emit("lfence_rdtsc", lf, true);
        emit("plain_rdtsc", pl, false);
        o << "}\n";
        o.close();
        std::printf("rmi_stages: lfence model_p50=%.1f window_p50=%.1f total_p50=%.1f | "
                    "plain model_p50=%.1f window_p50=%.1f total_p50=%.1f | width>=%.1f mism=%zu\n",
                    lf.model_p50, lf.window_p50, lf.total_p50,
                    pl.model_p50, pl.window_p50, pl.total_p50, width_mean, mismatches);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
