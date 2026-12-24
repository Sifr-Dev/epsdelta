// epsdelta tail-reversal verification tool (Phase 2 audit).
//
// Purpose: determine whether the RMI-vs-binary ordering reversal seen on
// fb/osm_cellids under --mode tail (isolated per-query latency) is a genuine
// property of serialized per-query access or an artifact of the lfence+rdtsc
// timer shape / cache-warming protocol.
//
// Design: for each dataset and each of the two indexes (binary, RMI main
// config buckets=16384/binary), ONE build, the SAME deterministic query sets
// (seed 42), and the SAME warming (an oracle verification pass over the same
// queries immediately precedes timing, identically for both indexes). Three
// timing shapes are then measured back-to-back in fixed order:
//   A) serialized_lfence_rdtsc : per-query lfence+rdtsc bracket, the exact
//      timer shape of the production tail mode (each sample is fenced, so
//      consecutive lookups cannot overlap in the out-of-order engine);
//   B) serialized_rdtsc_plain  : per-query rdtsc bracket WITHOUT lfence (the
//      CPU may overlap the timer reads with the lookup, so latencies can read
//      low; this isolates the fence's contribution to shape A);
//   C) pipelined_batch         : steady_clock over the full query loop (the
//      batch-protocol shape), median over --batch-reps repetition means.
// Every query is verified against the std::lower_bound oracle before timing
// (hard gate; the run aborts on any mismatch).
//
// Output: a JSON receipt (--out) plus a human-readable stdout summary.
//
// Usage: epsdelta_tail_verify --files data/raw/fb_200M_uint64.bin
//            --queries 100000 --seed 42 --batch-reps 7 --out results/foo.json

#include "dataset.hpp"
#include "index_factory.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

using namespace epsdelta;

struct Options {
    std::vector<std::string> files;
    std::string out = "tail_reversal_verify.json";
    std::size_t queries = 100000;
    std::size_t batch_reps = 7;
    std::uint64_t seed = 42;
};

void usage() {
    std::printf(
        "Usage: epsdelta_tail_verify --files <binary-u64...> [options]\n"
        "  --queries N       per-query samples per (index, kind) (default 100000)\n"
        "  --batch-reps R    pipelined-batch repetitions (default 7)\n"
        "  --seed S          deterministic query seed (default 42)\n"
        "  --out FILE        JSON receipt path\n");
}

std::size_t parse_size(const std::string& s, const char* flag) {
    try {
        std::size_t pos = 0;
        const unsigned long long v = std::stoull(s, &pos);
        if (pos != s.size()) throw std::invalid_argument("trailing characters");
        return static_cast<std::size_t>(v);
    } catch (...) {
        throw std::runtime_error(std::string("invalid value for ") + flag + ": " + s);
    }
}

Options parse_args(int argc, char** argv) {
    Options opt;
    std::vector<std::string> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= args.size()) throw std::runtime_error("missing value after " + a);
            return args[++i];
        };
        if (a == "--help" || a == "-h") {
            usage();
            std::exit(0);
        } else if (a == "--files" || a == "--file") {
            while (i + 1 < args.size() && !args[i + 1].starts_with("--")) {
                opt.files.push_back(args[++i]);
            }
        } else if (a == "--queries") {
            opt.queries = parse_size(next(), "--queries");
        } else if (a == "--batch-reps") {
            opt.batch_reps = parse_size(next(), "--batch-reps");
        } else if (a == "--seed") {
            opt.seed = static_cast<std::uint64_t>(parse_size(next(), "--seed"));
        } else if (a == "--out") {
            opt.out = next();
        } else if (!a.starts_with("-")) {
            opt.files.push_back(a);
        } else {
            throw std::runtime_error("unknown argument: " + a);
        }
    }
    if (opt.files.empty()) throw std::runtime_error("no input files: pass --files <binary-u64...>");
    if (opt.queries == 0 || opt.batch_reps == 0) {
        throw std::runtime_error("--queries and --batch-reps must be > 0");
    }
    return opt;
}

// ---------------------------------------------------------------------------
// Timers: the production tail shape (lfence+rdtsc) and a plain shape (rdtsc
// only). The memory clobber stops the compiler from moving either read across
// the lookup; the lfence also stops the CPU from overlapping the fenced
// reads with the lookup's loads, which is what makes shape A serialized.
// ---------------------------------------------------------------------------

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
    // Ticks -> ns over a ~250 ms busy interval.
    const auto w0 = std::chrono::steady_clock::now();
    const std::uint64_t t0 = read_lfence_rdtsc();
    while (std::chrono::steady_clock::now() - w0 < std::chrono::milliseconds(250)) {
    }
    const std::uint64_t t1 = read_lfence_rdtsc();
    const auto w1 = std::chrono::steady_clock::now();
    const double wall_ns = std::chrono::duration<double, std::nano>(w1 - w0).count();
    const double ticks = static_cast<double>(t1 - t0);
    if (ticks <= 0.0 || wall_ns <= 0.0) {
        throw std::runtime_error("timer calibration failed (zero interval)");
    }
    c.ns_per_tick = wall_ns / ticks;
    if (c.x86) c.tsc_ghz = 1.0 / c.ns_per_tick;

    // Null overhead: empty loops with each timer shape (same loop structure
    // as the measurement loops, minus the lookup).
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
        c.null_lfence_ns =
            std::chrono::duration<double, std::nano>(a1 - a0).count() /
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
        c.null_plain_ns =
            std::chrono::duration<double, std::nano>(a1 - a0).count() /
            static_cast<double>(n);
    }
    return c;
}

// ---------------------------------------------------------------------------
// Measurement shapes
// ---------------------------------------------------------------------------

template <bool Lfence>
std::vector<double> measure_serialized(const IIndex& index, const Keys& queries,
                                       double ns_per_tick) {
    std::vector<double> lat(queries.size());
    std::size_t sink = 0;
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const std::uint64_t t0 = Lfence ? read_lfence_rdtsc() : read_plain_rdtsc();
        const std::size_t r = index.lower_bound(queries[i]);
        const std::uint64_t t1 = Lfence ? read_lfence_rdtsc() : read_plain_rdtsc();
        sink += r;
        lat[i] = static_cast<double>(t1 - t0) * ns_per_tick;
    }
    g_sink = sink;
    return lat;
}

double measure_batch_rep(const IIndex& index, const Keys& queries) {
    const auto t0 = std::chrono::steady_clock::now();
    std::size_t sink = 0;
    for (std::uint64_t q : queries) {
        sink += index.lower_bound(q);
    }
    const auto t1 = std::chrono::steady_clock::now();
    g_sink = sink; // store once; the virtual calls cannot be elided
    return std::chrono::duration<double, std::nano>(t1 - t0).count() /
           static_cast<double>(queries.size());
}

double percentile_sorted(std::vector<double> v, double p) {
    if (v.empty()) return std::nan("");
    std::sort(v.begin(), v.end());
    const double idx = p * static_cast<double>(v.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(idx));
    const std::size_t hi = static_cast<std::size_t>(std::ceil(idx));
    if (lo == hi) return v[lo];
    return v[lo] + (v[hi] - v[lo]) * (idx - static_cast<double>(lo));
}

std::string fmt_double(double v) {
    if (std::isnan(v)) return "null";
    std::ostringstream oss;
    oss.precision(10);
    oss << v;
    return oss.str();
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += ch; break;
        }
    }
    return out;
}

std::string hostname() {
    char buf[256];
    if (gethostname(buf, sizeof(buf)) != 0) return "unknown";
    buf[sizeof(buf) - 1] = '\0';
    return buf;
}

std::vector<IndexConfig> verify_configs() {
    IndexConfig bin;
    bin.name = "binary";
    IndexConfig rmi;
    rmi.name = "rmi";
    rmi.rmi_buckets = 16384;
    rmi.rmi_mode = LastMileMode::Binary;
    return {bin, rmi};
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    try {
        opt = parse_args(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        usage();
        return 2;
    }

    try {
        const Calib calib = calibrate();
        std::fprintf(stderr,
                     "tail_verify: x86=%d ns_per_tick=%.6f tsc_ghz=%.6f "
                     "null_lfence_ns=%.3f null_plain_ns=%.3f queries=%zu reps=%zu seed=%llu\n",
                     calib.x86 ? 1 : 0, calib.ns_per_tick, calib.tsc_ghz,
                     calib.null_lfence_ns, calib.null_plain_ns, opt.queries,
                     opt.batch_reps, static_cast<unsigned long long>(opt.seed));

        const std::vector<IndexConfig> configs = verify_configs();
        std::ofstream out(opt.out, std::ios::trunc);
        if (!out) throw std::runtime_error("cannot open output: " + opt.out);

        out << "{\n";
        out << "  \"tool\": \"epsdelta_tail_verify\",\n";
        out << "  \"host\": \"" << json_escape(hostname()) << "\",\n";
        out << "  \"protocol\": {\n";
        out << "    \"purpose\": \"controlled check of the RMI-vs-binary tail-latency reversal (fb, osm_cellids)\",\n";
        out << "    \"queries_per_kind\": " << opt.queries << ",\n";
        out << "    \"seed\": " << opt.seed << ",\n";
        out << "    \"batch_reps\": " << opt.batch_reps << ",\n";
        out << "    \"indexes\": {\"binary\": \"binary\", \"rmi\": \"buckets=16384;mode=binary\"},\n";
        out << "    \"modes\": {\n";
        out << "      \"serialized_lfence_rdtsc\": \"per-query lfence+rdtsc bracket (production tail-mode timer shape; fenced samples cannot overlap across queries)\",\n";
        out << "      \"serialized_rdtsc_plain\": \"per-query rdtsc bracket without lfence (CPU may overlap timer reads with the lookup; isolates the fence's contribution)\",\n";
        out << "      \"pipelined_batch\": \"steady_clock over the full query loop (batch shape), median of rep means\"\n";
        out << "    },\n";
        out << "    \"warming\": \"oracle verification pass over the same query set immediately precedes the timing modes, identically for both indexes; modes run in fixed order A, B, C on the same built index, so the only difference between them is the timing shape\",\n";
        out << "    \"timer\": {\"x86\": " << (calib.x86 ? "true" : "false")
            << ", \"tsc_ghz\": " << fmt_double(calib.tsc_ghz)
            << ", \"ns_per_tick\": " << fmt_double(calib.ns_per_tick) << "},\n";
        out << "    \"null_overhead_ns\": {\"lfence_pair\": " << fmt_double(calib.null_lfence_ns)
            << ", \"plain_pair\": " << fmt_double(calib.null_plain_ns) << "},\n";
        out << "    \"correctness_gate\": \"every query verified against the std::lower_bound oracle before timing; the run aborts on any mismatch\",\n";
        out << "    \"percentile_method\": \"linear interpolation on sorted raw samples\"\n";
        out << "  },\n";
        out << "  \"results\": [\n";

        bool first_result = true;
        // Collected for the checks block: per dataset, existing kind.
        struct Row {
            std::string dataset;
            std::string index;
            std::string query_kind;
            double a_p50 = 0, a_p95 = 0, a_p99 = 0, a_mean = 0;
            double b_p50 = 0, b_p95 = 0, b_p99 = 0, b_mean = 0;
            double c_median = 0;
            std::vector<double> c_reps;
            std::size_t n_samples = 0;
            std::size_t mismatches = 0;
        };
        std::vector<Row> rows;

        for (const std::string& file : opt.files) {
            const std::string dataset = std::filesystem::path(file).stem().string();
            Keys loaded = load_binary_u64(file);
            const PrepareStats prep = sort_and_dedup(loaded);
            if (!prep.was_sorted || prep.duplicates_removed > 0) {
                std::fprintf(stderr,
                             "warning: %s was %ssorted with %zu duplicate(s); "
                             "sorted+deduped\n",
                             file.c_str(), prep.was_sorted ? "" : "not ",
                             prep.duplicates_removed);
            }
            const Keys& data = loaded;
            const QuerySets queries = generate_queries(data, opt.queries, opt.seed);

            // Oracle expected positions, computed once for all configs/kinds.
            std::vector<std::size_t> expected_existing, expected_missing;
            auto fill_expected = [&](const Keys& qs, std::vector<std::size_t>& dst) {
                dst.reserve(qs.size());
                for (std::uint64_t q : qs) {
                    dst.push_back(static_cast<std::size_t>(
                        std::lower_bound(data.begin(), data.end(), q) - data.begin()));
                }
            };
            fill_expected(queries.existing, expected_existing);
            fill_expected(queries.missing, expected_missing);

            for (const IndexConfig& cfg : configs) {
                const std::string canon = canonical_index_name(cfg.name);
                if (canon.empty() || !index_available(canon)) {
                    std::fprintf(stderr, "warning: index '%s' unavailable; skipped\n",
                                 cfg.name.c_str());
                    continue;
                }
                auto index = make_index(cfg);
                const auto b0 = std::chrono::steady_clock::now();
                index->build(data);
                const auto b1 = std::chrono::steady_clock::now();
                const double build_ms =
                    std::chrono::duration<double, std::milli>(b1 - b0).count();
                const std::string label = config_label(cfg, index.get());

                const std::pair<const char*, const Keys*> kinds[] = {
                    {"existing", &queries.existing},
                    {"missing", &queries.missing},
                };
                for (const auto& [kind_name, qs] : kinds) {
                    if (qs->empty()) continue;
                    const std::vector<std::size_t>& expected =
                        kind_name[0] == 'e' ? expected_existing : expected_missing;

                    // Correctness gate (doubles as warmup for this kind).
                    std::size_t mismatches = 0;
                    for (std::size_t i = 0; i < qs->size(); ++i) {
                        if (index->lower_bound((*qs)[i]) != expected[i]) ++mismatches;
                    }
                    if (mismatches > 0) {
                        throw std::runtime_error(
                            "tail_verify: correctness gate FAILED for " + dataset + " " +
                            canon + " " + kind_name + ": " + std::to_string(mismatches));
                    }

                    // A: serialized lfence+rdtsc (production tail shape).
                    std::vector<double> lat_a =
                        measure_serialized<true>(*index, *qs, calib.ns_per_tick);
                    // B: serialized plain rdtsc (no fence).
                    std::vector<double> lat_b =
                        measure_serialized<false>(*index, *qs, calib.ns_per_tick);
                    // C: pipelined batch, R reps, median of rep means.
                    std::vector<double> rep_means;
                    rep_means.reserve(opt.batch_reps);
                    for (std::size_t r = 0; r < opt.batch_reps; ++r) {
                        rep_means.push_back(measure_batch_rep(*index, *qs));
                    }
                    std::vector<double> sorted_reps = rep_means;
                    std::sort(sorted_reps.begin(), sorted_reps.end());
                    const double c_median = sorted_reps[sorted_reps.size() / 2];

                    Row row;
                    row.dataset = dataset;
                    row.index = canon;
                    row.query_kind = kind_name;
                    row.a_p50 = percentile_sorted(lat_a, 0.50);
                    row.a_p95 = percentile_sorted(lat_a, 0.95);
                    row.a_p99 = percentile_sorted(lat_a, 0.99);
                    row.a_mean = std::accumulate(lat_a.begin(), lat_a.end(), 0.0);
                    row.a_mean /= static_cast<double>(lat_a.size());
                    row.b_p50 = percentile_sorted(lat_b, 0.50);
                    row.b_p95 = percentile_sorted(lat_b, 0.95);
                    row.b_p99 = percentile_sorted(lat_b, 0.99);
                    row.b_mean = std::accumulate(lat_b.begin(), lat_b.end(), 0.0);
                    row.b_mean /= static_cast<double>(lat_b.size());
                    row.c_median = c_median;
                    row.c_reps = rep_means;
                    row.n_samples = qs->size();
                    row.mismatches = mismatches;
                    rows.push_back(row);

                    if (!first_result) out << ",\n";
                    first_result = false;
                    out << "    {\n";
                    out << "      \"dataset\": \"" << json_escape(dataset) << "\",\n";
                    out << "      \"n\": " << data.size() << ",\n";
                    out << "      \"index\": \"" << json_escape(canon) << "\",\n";
                    out << "      \"config\": \"" << json_escape(label) << "\",\n";
                    out << "      \"query_kind\": \"" << kind_name << "\",\n";
                    out << "      \"build_ms\": " << fmt_double(build_ms) << ",\n";
                    out << "      \"n_samples\": " << row.n_samples << ",\n";
                    out << "      \"verify_mismatches\": " << row.mismatches << ",\n";
                    out << "      \"serialized_lfence_rdtsc\": {\"p50\": " << fmt_double(row.a_p50)
                        << ", \"p95\": " << fmt_double(row.a_p95)
                        << ", \"p99\": " << fmt_double(row.a_p99)
                        << ", \"mean\": " << fmt_double(row.a_mean) << "},\n";
                    out << "      \"serialized_rdtsc_plain\": {\"p50\": " << fmt_double(row.b_p50)
                        << ", \"p95\": " << fmt_double(row.b_p95)
                        << ", \"p99\": " << fmt_double(row.b_p99)
                        << ", \"mean\": " << fmt_double(row.b_mean) << "},\n";
                    out << "      \"pipelined_batch\": {\"median_of_rep_means\": "
                        << fmt_double(row.c_median) << ", \"rep_means\": [";
                    for (std::size_t r = 0; r < row.c_reps.size(); ++r) {
                        if (r) out << ", ";
                        out << fmt_double(row.c_reps[r]);
                    }
                    out << "]},\n";
                    out << "      \"ratios\": {\"lfence_p50_over_batch\": "
                        << fmt_double(row.a_p50 / row.c_median)
                        << ", \"plain_p50_over_batch\": " << fmt_double(row.b_p50 / row.c_median)
                        << "}\n";
                    out << "    }";

                    std::printf(
                        "%s %s %s: A(lfence) p50=%.1f p95=%.1f p99=%.1f | "
                        "B(plain) p50=%.1f p95=%.1f p99=%.1f | "
                        "C(batch) med=%.1f | ratios A/C=%.3f B/C=%.3f\n",
                        dataset.c_str(), canon.c_str(), kind_name,
                        row.a_p50, row.a_p95, row.a_p99, row.b_p50, row.b_p95, row.b_p99,
                        row.c_median, row.a_p50 / row.c_median, row.b_p50 / row.c_median);
                }
            }
        }

        out << "\n  ],\n";

        // ---- checks block: per dataset and query kind, RMI vs binary ----
        out << "  \"checks\": {\n";
        bool first_check = true;
        auto find_row = [&](const std::string& ds, const std::string& idx,
                            const std::string& kind) -> const Row* {
            for (const Row& r : rows) {
                if (r.dataset == ds && r.index == idx && r.query_kind == kind) return &r;
            }
            return nullptr;
        };
        for (const std::string& file : opt.files) {
            const std::string dataset = std::filesystem::path(file).stem().string();
            for (const char* kind_c : {"existing", "missing"}) {
                const std::string kind = kind_c;
                const Row* bin = find_row(dataset, "binary", kind);
                const Row* rmi = find_row(dataset, "rmi", kind);
                if (!bin || !rmi) continue;
                const bool rev_lfence = rmi->a_p50 < bin->a_p50;
                const bool rev_plain = rmi->b_p50 < bin->b_p50;
                const bool rev_p99 = rmi->a_p99 < bin->a_p99;
                const double gap_lfence = std::fabs(bin->a_p50 - rmi->a_p50);
                const double gap_plain = std::fabs(bin->b_p50 - rmi->b_p50);
                const bool batch_favors_binary = bin->c_median < rmi->c_median;
                if (!first_check) out << ",\n";
                first_check = false;
                out << "    \"" << json_escape(dataset) << "_" << kind << "\": {\n";
                out << "      \"rmi_p50_lfence\": " << fmt_double(rmi->a_p50) << ",\n";
                out << "      \"binary_p50_lfence\": " << fmt_double(bin->a_p50) << ",\n";
                out << "      \"reversal_lfence_p50\": " << (rev_lfence ? "true" : "false") << ",\n";
                out << "      \"reversal_gap_lfence_p50_ns\": " << fmt_double(gap_lfence) << ",\n";
                out << "      \"rmi_p99_lfence\": " << fmt_double(rmi->a_p99) << ",\n";
                out << "      \"binary_p99_lfence\": " << fmt_double(bin->a_p99) << ",\n";
                out << "      \"reversal_lfence_p99\": " << (rev_p99 ? "true" : "false") << ",\n";
                out << "      \"rmi_p50_plain\": " << fmt_double(rmi->b_p50) << ",\n";
                out << "      \"binary_p50_plain\": " << fmt_double(bin->b_p50) << ",\n";
                out << "      \"reversal_plain_p50\": " << (rev_plain ? "true" : "false") << ",\n";
                out << "      \"reversal_gap_plain_p50_ns\": " << fmt_double(gap_plain) << ",\n";
                out << "      \"rmi_batch\": " << fmt_double(rmi->c_median) << ",\n";
                out << "      \"binary_batch\": " << fmt_double(bin->c_median) << ",\n";
                out << "      \"batch_favors_binary\": "
                    << (batch_favors_binary ? "true" : "false") << ",\n";
                out << "      \"binary_lfence_p50_over_batch\": "
                    << fmt_double(bin->a_p50 / bin->c_median) << ",\n";
                out << "      \"rmi_lfence_p50_over_batch\": "
                    << fmt_double(rmi->a_p50 / rmi->c_median) << ",\n";
                out << "      \"null_overhead_lfence_ns\": "
                    << fmt_double(calib.null_lfence_ns) << ",\n";
                out << "      \"overhead_below_reversal_gap\": "
                    << (calib.null_lfence_ns < gap_lfence ? "true" : "false") << "\n";
                out << "    }";
            }
        }
        out << "\n  }\n";
        out << "}\n";
        out.close();

        std::printf("tail_verify: wrote %s\n", opt.out.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
