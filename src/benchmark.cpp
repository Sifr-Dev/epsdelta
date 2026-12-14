// epsdelta benchmark harness.
//
// Loads one binary uint64 dataset at a time (native endian, SOSD layout),
// sorts/dedups it (reporting any change), generates deterministic
// existing/missing query batches, and appends one CSV row per
// (dataset, index config, query kind, repetition) to --out:
//
//   dataset,n,index,config,query_kind,repetition,lookup_ns_per_query,
//   build_ms,size_bytes_total,size_bytes_index_only,bytes_per_key,
//   max_abs_error
//
// Build time in a row is that repetition's own fresh build; lookup latency
// is total batch time / queries-per-batch. Memory columns come from the
// just-built index (see IIndex accounting in include/index.hpp).
//
// Modes (--mode):
//   main           one config per index in --indexes (default all four)
//   scaling        --indexes at dataset prefixes of 1e5, 1e6, 1e7, all keys
//                  (values above n collapse; duplicates removed)
//   ablation_pgm   PGM only, eps in {4,16,64,256,1024}
//   ablation_rmi   RMI only: buckets {16,256,1024,16384} at --rmi-mode plus
//                  both last-mile modes at --rmi-buckets (deduplicated)
//
// --case-study <out.json> is mutually exclusive in spirit: it builds the
// RMI over each input dataset and dumps per-bucket errors/slope/intercept
// as JSON, then exits without benchmarking.
#include "dataset.hpp"
#include "index_factory.hpp"
#include "two_stage_rmi.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace epsdelta;

struct Options {
    std::vector<std::string> files;
    std::string out = "results.csv";
    std::string mode = "main";
    std::string indexes_csv = "binary,rmi,pgm,tlx";
    std::string case_study; // empty = benchmark mode
    std::size_t pgm_eps = 64;
    std::size_t rmi_buckets = 1024;
    LastMileMode rmi_mode = LastMileMode::Binary;
    std::size_t n_limit = 0; // first N keys; 0 = all
    std::size_t repetitions = 7;
    std::size_t warmup = 1;
    std::size_t queries_per_batch = 100000;
    std::uint64_t seed = 42;
};

void usage() {
    std::printf(
        "Usage: epsdelta_benchmark --files <binary-u64...> [options]\n"
        "  --out FILE            CSV output (appended; header written if new)\n"
        "  --mode main|scaling|ablation_pgm|ablation_rmi\n"
        "  --indexes a,b,c       binary|rmi|pgm|tlx (main/scaling modes)\n"
        "  --pgm-eps N           requested PGM epsilon (default 64)\n"
        "  --rmi-buckets B       RMI buckets (default 1024)\n"
        "  --rmi-mode binary|linear\n"
        "  --n N                 use first N keys of each dataset (0 = all)\n"
        "  --repetitions R       timed repetitions per config (default 7)\n"
        "  --warmup W            warmup batches before timing (default 1)\n"
        "  --queries-per-batch Q batch size per query kind (default 100000)\n"
        "  --seed S              deterministic query seed (default 42)\n"
        "  --case-study OUT.json dump RMI bucket errors per dataset, then exit\n");
}

std::size_t parse_size(const std::string& s, const char* flag) {
    try {
        std::size_t pos = 0;
        const unsigned long long v = std::stoull(s, &pos);
        if (pos != s.size()) {
            throw std::invalid_argument("trailing characters");
        }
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
            if (i + 1 >= args.size()) {
                throw std::runtime_error("missing value after " + a);
            }
            return args[++i];
        };
        if (a == "--help" || a == "-h") {
            usage();
            std::exit(0);
        } else if (a == "--files" || a == "--file" || a == "--data") {
            // Consume following non-flag tokens as the file list.
            while (i + 1 < args.size() && !args[i + 1].starts_with("--")) {
                opt.files.push_back(args[++i]);
            }
        } else if (a == "--out") {
            opt.out = next();
        } else if (a == "--mode") {
            opt.mode = next();
        } else if (a == "--indexes") {
            opt.indexes_csv = next();
        } else if (a == "--pgm-eps") {
            opt.pgm_eps = parse_size(next(), "--pgm-eps");
        } else if (a == "--rmi-buckets") {
            opt.rmi_buckets = parse_size(next(), "--rmi-buckets");
        } else if (a == "--rmi-mode") {
            const std::string m = next();
            if (m == "binary") {
                opt.rmi_mode = LastMileMode::Binary;
            } else if (m == "linear") {
                opt.rmi_mode = LastMileMode::Linear;
            } else {
                throw std::runtime_error("--rmi-mode must be binary|linear, got: " + m);
            }
        } else if (a == "--n") {
            opt.n_limit = parse_size(next(), "--n");
        } else if (a == "--repetitions") {
            opt.repetitions = parse_size(next(), "--repetitions");
        } else if (a == "--warmup") {
            opt.warmup = parse_size(next(), "--warmup");
        } else if (a == "--queries-per-batch") {
            opt.queries_per_batch = parse_size(next(), "--queries-per-batch");
        } else if (a == "--seed") {
            opt.seed = static_cast<std::uint64_t>(parse_size(next(), "--seed"));
        } else if (a == "--case-study") {
            opt.case_study = next();
        } else if (!a.starts_with("-")) {
            opt.files.push_back(a); // positional file argument
        } else {
            throw std::runtime_error("unknown argument: " + a);
        }
    }
    if (opt.files.empty()) {
        throw std::runtime_error("no input files: pass --files <binary-u64...>");
    }
    if (opt.repetitions == 0 || opt.queries_per_batch == 0) {
        throw std::runtime_error("--repetitions and --queries-per-batch must be > 0");
    }
    if (opt.mode != "main" && opt.mode != "scaling" && opt.mode != "ablation_pgm" &&
        opt.mode != "ablation_rmi") {
        throw std::runtime_error("unknown --mode: " + opt.mode);
    }
    return opt;
}

std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
            out.push_back(item);
        }
    }
    return out;
}

std::string csv_escape(const std::string& s) {
    if (s.find_first_of(",\" \n") == std::string::npos) {
        return s;
    }
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out += c;
        }
    }
    out += "\"";
    return out;
}

std::string fmt_double(double v) {
    if (std::isnan(v)) {
        return "nan";
    }
    std::ostringstream oss;
    oss << std::setprecision(10) << v;
    return oss.str();
}

std::vector<IndexConfig> configs_for_mode(const Options& opt) {
    std::vector<IndexConfig> configs;
    if (opt.mode == "ablation_pgm") {
        for (std::size_t eps : {4, 16, 64, 256, 1024}) {
            IndexConfig c;
            c.name = "pgm";
            c.pgm_epsilon = eps;
            configs.push_back(c);
        }
        return configs;
    }
    if (opt.mode == "ablation_rmi") {
        auto add = [&](std::size_t buckets, LastMileMode mode) {
            for (const IndexConfig& c : configs) {
                if (c.rmi_buckets == buckets && c.rmi_mode == mode) {
                    return;
                }
            }
            IndexConfig c;
            c.name = "rmi";
            c.rmi_buckets = buckets;
            c.rmi_mode = mode;
            configs.push_back(c);
        };
        for (std::size_t b : {16, 256, 1024, 16384}) {
            add(b, opt.rmi_mode);
        }
        add(opt.rmi_buckets, LastMileMode::Binary);
        add(opt.rmi_buckets, LastMileMode::Linear);
        return configs;
    }
    for (const std::string& name : split_csv(opt.indexes_csv)) {
        IndexConfig c;
        c.name = name;
        c.pgm_epsilon = opt.pgm_eps;
        c.rmi_buckets = opt.rmi_buckets;
        c.rmi_mode = opt.rmi_mode;
        configs.push_back(c);
    }
    return configs;
}

volatile std::size_t g_sink = 0; // keeps lookup loops observable

double run_batch(const IIndex& index, const Keys& queries) {
    const auto t0 = std::chrono::steady_clock::now();
    std::size_t sink = 0;
    for (std::uint64_t q : queries) {
        sink += index.lower_bound(q);
    }
    const auto t1 = std::chrono::steady_clock::now();
    g_sink = sink; // store once; the virtual calls above cannot be elided
    return std::chrono::duration<double, std::nano>(t1 - t0).count();
}

void write_case_study(const Options& opt) {
    std::ofstream out(opt.case_study);
    if (!out) {
        throw std::runtime_error("cannot open case-study output: " + opt.case_study);
    }
    out << "[\n";
    bool first_ds = true;
    for (const std::string& file : opt.files) {
        Keys data = load_binary_u64(file);
        sort_and_dedup(data);
        data = first_n(data, opt.n_limit);
        TwoStageRMI rmi(TwoStageRMI::Params{opt.rmi_buckets, opt.rmi_mode});
        rmi.build(data);
        if (!first_ds) {
            out << ",\n";
        }
        first_ds = false;
        out << "  {\"dataset\": \"" << std::filesystem::path(file).stem().string()
            << "\", \"n\": " << data.size()
            << ", \"buckets\": " << rmi.bucket_count()
            << ", \"mode\": \"" << to_string(opt.rmi_mode) << "\""
            << ", \"max_abs_error\": " << fmt_double(rmi.max_abs_error()) << ", \"bucket_errors\": [";
        bool first = true;
        std::size_t bi = 0;
        for (const auto& b : rmi.buckets()) {
            if (!first) {
                out << ",";
            }
            first = false;
            const double slope = static_cast<double>(b.slope);
            const double intercept = static_cast<double>(b.intercept);
            const std::int64_t bucket_max_abs =
                std::max(b.min_err < 0 ? -b.min_err : b.min_err,
                         b.max_err < 0 ? -b.max_err : b.max_err);
            out << "\n    {\"bucket\": " << bi++ << ", \"seg_start\": " << b.seg_start
                << ", \"seg_end\": " << b.seg_end << ", \"first_key\": " << b.first_key
                << ", \"slope\": " << fmt_double(slope)
                << ", \"intercept\": " << fmt_double(intercept) << ", \"min_err\": " << b.min_err
                << ", \"max_err\": " << b.max_err
                << ", \"max_abs_error\": " << bucket_max_abs << "}";
        }
        if (!rmi.buckets().empty()) {
            out << "\n  ";
        }
        out << "]}";
        std::fprintf(stderr, "case-study: %s n=%zu buckets=%zu max_abs_error=%s\n",
                     file.c_str(), data.size(), rmi.bucket_count(),
                     fmt_double(rmi.max_abs_error()).c_str());
    }
    out << "\n]\n";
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
        if (!opt.case_study.empty()) {
            write_case_study(opt);
            return 0;
        }

        const std::vector<IndexConfig> configs = configs_for_mode(opt);

        std::ofstream csv(opt.out, std::ios::app);
        if (!csv) {
            throw std::runtime_error("cannot open output CSV: " + opt.out);
        }
        std::error_code ec;
        if (!std::filesystem::exists(opt.out, ec) ||
            std::filesystem::file_size(opt.out, ec) == 0) {
            csv << "dataset,n,index,config,query_kind,repetition,lookup_ns_per_query,"
                   "build_ms,size_bytes_total,size_bytes_index_only,bytes_per_key,max_abs_error\n";
        }

        for (const std::string& file : opt.files) {
            const std::string dataset = std::filesystem::path(file).stem().string();
            Keys loaded = load_binary_u64(file);
            const PrepareStats prep = sort_and_dedup(loaded);
            if (!prep.was_sorted || prep.duplicates_removed > 0) {
                std::fprintf(stderr,
                             "warning: %s was %ssorted with %zu duplicate(s); "
                             "sorted+deduped before benchmarking\n",
                             file.c_str(), prep.was_sorted ? "" : "not ", prep.duplicates_removed);
            }

            // Sub-dataset sizes: one in main/ablation modes, a ladder in scaling.
            std::vector<std::size_t> sizes;
            if (opt.mode == "scaling") {
                for (std::size_t cand : {std::size_t(100000), std::size_t(1000000),
                                         std::size_t(10000000), loaded.size()}) {
                    const std::size_t s = std::min(cand, loaded.size());
                    if (!sizes.empty() && sizes.back() == s) {
                        continue;
                    }
                    sizes.push_back(s);
                }
                if (sizes.empty()) {
                    sizes.push_back(0);
                }
            } else {
                sizes.push_back(opt.n_limit == 0 ? loaded.size()
                                                 : std::min(opt.n_limit, loaded.size()));
            }

            for (std::size_t sz : sizes) {
                const Keys data = first_n(loaded, sz);
                const QuerySets queries = generate_queries(data, opt.queries_per_batch, opt.seed);
                const std::pair<const char*, const Keys*> kinds[] = {
                    {"existing", &queries.existing},
                    {"missing", &queries.missing},
                };

                for (const IndexConfig& cfg : configs) {
                    const std::string canon = canonical_index_name(cfg.name);
                    if (canon.empty()) {
                        std::fprintf(stderr, "warning: unknown index '%s'; skipped\n",
                                     cfg.name.c_str());
                        continue;
                    }
                    if (!index_available(canon)) {
                        std::fprintf(stderr,
                                     "warning: index '%s' not compiled in "
                                     "(dependency fetch failed); skipped\n",
                                     canon.c_str());
                        continue;
                    }

                    // Warmup on a throwaway build.
                    try {
                        auto warm = make_index(cfg);
                        warm->build(data);
                        for (int w = 0; w < static_cast<int>(opt.warmup); ++w) {
                            for (const auto& [kind_name, qs] : kinds) {
                                if (!qs->empty()) {
                                    (void)kind_name;
                                    (void)run_batch(*warm, *qs);
                                }
                            }
                        }
                    } catch (const std::exception& e) {
                        std::fprintf(stderr, "warning: warmup build failed for %s: %s; skipped\n",
                                     canon.c_str(), e.what());
                        continue;
                    }

                    std::vector<double> build_times;
                    for (std::size_t rep = 0; rep < opt.repetitions; ++rep) {
                        auto index = make_index(cfg);
                        const auto t0 = std::chrono::steady_clock::now();
                        index->build(data);
                        const auto t1 = std::chrono::steady_clock::now();
                        const double build_ms =
                            std::chrono::duration<double, std::milli>(t1 - t0).count();
                        build_times.push_back(build_ms);

                        const std::string label = config_label(cfg, index.get());
                        const std::size_t total = index->total_bytes();
                        const std::size_t only = index->size_bytes();
                        const double bpk = data.empty()
                                               ? 0.0
                                               : static_cast<double>(total) /
                                                     static_cast<double>(data.size());
                        for (const auto& [kind_name, qs] : kinds) {
                            if (qs->empty()) {
                                continue;
                            }
                            const double ns = run_batch(*index, *qs);
                            const double ns_per_query =
                                ns / static_cast<double>(qs->size());
                            csv << csv_escape(dataset) << ',' << data.size() << ','
                                << csv_escape(canon) << ',' << csv_escape(label) << ','
                                << kind_name << ',' << rep << ',' << fmt_double(ns_per_query)
                                << ',' << fmt_double(build_ms) << ',' << total << ',' << only
                                << ',' << fmt_double(bpk) << ','
                                << fmt_double(index->max_abs_error()) << '\n';
                        }
                    }
                    std::vector<double> sorted_builds = build_times;
                    std::sort(sorted_builds.begin(), sorted_builds.end());
                    const double median_build =
                        sorted_builds.empty() ? 0.0 : sorted_builds[sorted_builds.size() / 2];
                    std::printf("%s n=%zu index=%s config=%s median_build_ms=%.3f\n",
                                dataset.c_str(), data.size(), canon.c_str(),
                                config_label(cfg).c_str(), median_build);
                    csv.flush();
                }
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    (void)g_sink;
    return 0;
}
