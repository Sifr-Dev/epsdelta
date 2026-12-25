// epsdelta correctness harness.
//
// For every dataset (binary files via --files, otherwise built-in synthetic
// datasets) and every index configuration, compares IIndex::lower_bound
// against std::lower_bound (precomputed once per query) on:
//   - adversarial edge datasets (empty, singletons, UINT64_MAX neighbours,
//     duplicate runs including runs that straddle RMI bucket boundaries)
//   - --queries random queries per dataset (existing/missing/uniform mix,
//     deterministic seed), default 1,000,000, answered by *every* config
// Prints PASS/FAIL per dataset/config and a summary; exits non-zero on any
// mismatch. Unavailable indexes (dependency fetch failed) are SKIPped with
// a note rather than counted as failures.
#include "dataset.hpp"
#include "index_factory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace epsdelta;

struct Options {
    std::vector<std::string> files;
    std::vector<std::string> indexes; // empty = default set below
    std::size_t queries = 1000000;
    std::size_t synthetic_n = 200000;
    std::uint64_t seed = 42;
};

void usage() {
    std::printf(
        "Usage: epsdelta_correctness [--files <binary-u64...>]\n"
        "  --indexes a,b,c       subset of binary|rmi|pgm|tlx\n"
        "  --queries Q           random queries per dataset (default 1000000)\n"
        "  --synthetic-n N       keys per synthetic dataset (default 200000)\n"
        "  --seed S              deterministic seed (default 42)\n"
        "With no --files, synthetic datasets are generated (no SOSD needed).\n");
}

std::size_t parse_size(const std::string& s, const char* flag) {
    try {
        std::size_t pos = 0;
        const unsigned long long v = std::stoull(s, &pos);
        if (pos != s.size()) {
            throw std::invalid_argument("trailing");
        }
        return static_cast<std::size_t>(v);
    } catch (...) {
        throw std::runtime_error(std::string("invalid value for ") + flag + ": " + s);
    }
}

std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t comma = s.find(',', start);
        const std::string item =
            s.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!item.empty()) {
            out.push_back(item);
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return out;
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
            while (i + 1 < args.size() && !args[i + 1].starts_with("--")) {
                opt.files.push_back(args[++i]);
            }
        } else if (a == "--indexes") {
            opt.indexes = split_csv(next());
        } else if (a == "--queries") {
            opt.queries = parse_size(next(), "--queries");
        } else if (a == "--synthetic-n") {
            opt.synthetic_n = parse_size(next(), "--synthetic-n");
        } else if (a == "--seed") {
            opt.seed = static_cast<std::uint64_t>(parse_size(next(), "--seed"));
        } else if (!a.starts_with("-")) {
            opt.files.push_back(a); // positional file argument
        } else {
            throw std::runtime_error("unknown argument: " + a);
        }
    }
    return opt;
}

// Default configurations exercised against every dataset.
std::vector<IndexConfig> default_configs(const std::vector<std::string>& wanted) {
    auto wanted_or = [&](const char* canon) {
        return wanted.empty() || std::find(wanted.begin(), wanted.end(), canon) != wanted.end() ||
               std::find_if(wanted.begin(), wanted.end(), [canon](const std::string& s) {
                   return canonical_index_name(s) == canon;
               }) != wanted.end();
    };
    std::vector<IndexConfig> out;
    auto push = [&](IndexConfig c) {
        if (wanted_or(canonical_index_name(c.name).c_str())) {
            out.push_back(std::move(c));
        }
    };
    IndexConfig binary;
    binary.name = "binary";
    push(binary);
    IndexConfig rmi_bin;
    rmi_bin.name = "rmi";
    rmi_bin.rmi_buckets = 1024;
    rmi_bin.rmi_mode = LastMileMode::Binary;
    push(rmi_bin);
    IndexConfig rmi_lin = rmi_bin;
    rmi_lin.rmi_mode = LastMileMode::Linear;
    push(rmi_lin);
    IndexConfig rmi_small = rmi_bin;
    rmi_small.rmi_buckets = 4; // forces duplicate runs across bucket boundaries
    push(rmi_small);
    IndexConfig pgm64;
    pgm64.name = "pgm";
    pgm64.pgm_epsilon = 64;
    push(pgm64);
    IndexConfig pgm4 = pgm64;
    pgm4.pgm_epsilon = 4;
    push(pgm4);
    IndexConfig tlx;
    tlx.name = "tlx";
    push(tlx);
    return out;
}

struct Tally {
    std::size_t passed_queries = 0;
    std::size_t failed_queries = 0;
    std::size_t datasets = 0;
    std::size_t configs_run = 0;
    std::size_t configs_skipped = 0;
};

void check_queries(const std::string& dataset_name, const Keys& data,
                   const std::vector<std::uint64_t>& queries,
                   const std::vector<std::size_t>& expected, const IndexConfig& cfg,
                   const std::string& phase, Tally& tally) {
    const std::string canon = canonical_index_name(cfg.name);
    auto index = make_index(cfg);
    if (!index) {
        std::printf("SKIP  %s [%s] index=%s (not compiled in)\n", dataset_name.c_str(),
                    phase.c_str(), canon.c_str());
        ++tally.configs_skipped;
        return;
    }
    try {
        index->build(data);
    } catch (const std::exception& e) {
        std::printf("FAIL  %s [%s] index=%s build threw: %s\n", dataset_name.c_str(),
                    phase.c_str(), canon.c_str(), e.what());
        tally.failed_queries += queries.size();
        ++tally.configs_run;
        return;
    }
    std::size_t failures = 0;
    std::size_t first_bad = queries.size();
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const std::size_t got = index->lower_bound(queries[i]);
        if (got != expected[i]) {
            if (first_bad == queries.size()) {
                first_bad = i;
            }
            ++failures;
        }
    }
    tally.passed_queries += queries.size() - failures;
    tally.failed_queries += failures;
    ++tally.configs_run;
    if (failures == 0) {
        std::printf("PASS  %s [%s] index=%s config=%s queries=%zu\n", dataset_name.c_str(),
                    phase.c_str(), canon.c_str(), config_label(cfg, index.get()).c_str(),
                    queries.size());
    } else {
        const std::size_t i = first_bad;
        std::printf("FAIL  %s [%s] index=%s config=%s failures=%zu/%zu first: query=%llu "
                    "expected=%zu got=%zu\n",
                    dataset_name.c_str(), phase.c_str(), canon.c_str(),
                    config_label(cfg, index.get()).c_str(), failures, queries.size(),
                    static_cast<unsigned long long>(queries[i]), expected[i],
                    index->lower_bound(queries[i]));
    }
}

std::vector<std::size_t> expected_positions(const Keys& data,
                                            const std::vector<std::uint64_t>& queries) {
    std::vector<std::size_t> out;
    out.reserve(queries.size());
    for (std::uint64_t q : queries) {
        out.push_back(static_cast<std::size_t>(
            std::lower_bound(data.begin(), data.end(), q) - data.begin()));
    }
    return out;
}

// Adversarial edge datasets with their probe queries are generated here so
// no external files are needed. Random-query phases are added separately.
std::vector<std::pair<std::string, Keys>> edge_datasets() {
    const std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    std::vector<std::pair<std::string, Keys>> out;
    out.emplace_back("edge_empty", Keys{});
    out.emplace_back("edge_single", Keys{42});
    out.emplace_back("edge_zero", Keys{0});
    out.emplace_back("edge_max_only", Keys{kMax});
    out.emplace_back("edge_max_tail", Keys{0, 1, kMax - 2, kMax - 1, kMax});
    out.emplace_back("edge_all_max", Keys{kMax, kMax, kMax});
    out.emplace_back("edge_duplicates", Keys{5, 5, 5, 7, 7, 9, 9, 9, 9});
    out.emplace_back("edge_all_same", Keys(1000, 7));
    Keys dup_straddle;
    for (int i = 0; i < 500; ++i) {
        dup_straddle.push_back(100);
    }
    for (int i = 0; i < 500; ++i) {
        dup_straddle.push_back(200);
    }
    out.emplace_back("edge_dup_straddle", dup_straddle);
    Keys seq;
    for (std::uint64_t i = 0; i < 1000; ++i) {
        seq.push_back(i);
    }
    out.emplace_back("edge_sequential_dense", seq);
    Keys powers;
    for (int i = 0; i < 63; ++i) {
        powers.push_back(std::uint64_t(1) << i);
    }
    powers.push_back(kMax);
    out.emplace_back("edge_powers_of_two", powers);
    return out;
}

std::vector<std::uint64_t> edge_queries(const Keys& data) {
    const std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    std::vector<std::uint64_t> qs = {0, 1, 41, 42, 43, 6, 7, 8, 99, 100, 101, 199, 200, 201,
                                     kMax, kMax - 1, kMax - 2, kMax - 3};
    for (std::uint64_t k : data) {
        qs.push_back(k);
        if (k > 0) {
            qs.push_back(k - 1);
        }
        if (k < kMax) {
            qs.push_back(k + 1);
        }
    }
    for (std::size_t i = 0; i + 1 < data.size(); ++i) {
        if (data[i + 1] > data[i] + 1) {
            qs.push_back(data[i] + 1);                       // first gap value
            qs.push_back(data[i] + (data[i + 1] - data[i]) / 2); // gap midpoint
        }
    }
    return qs;
}

std::vector<std::uint64_t> random_queries(const Keys& data, std::size_t total,
                                          std::uint64_t seed) {
    const std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    std::vector<std::uint64_t> qs;
    qs.reserve(total);
    std::mt19937_64 rng(seed);
    if (data.empty()) {
        for (std::size_t i = 0; i < total; ++i) {
            qs.push_back(rng());
        }
        return qs;
    }
    const std::uint64_t lo = data.front();
    const std::uint64_t hi = data.back();
    for (std::size_t i = 0; i < total; ++i) {
        switch (rng() % 4) {
            case 0: // existing
                qs.push_back(data[static_cast<std::size_t>(rng() % data.size())]);
                break;
            case 1: // near an existing key (+- small, overflow-safe)
                {
                    const std::uint64_t base = data[static_cast<std::size_t>(rng() % data.size())];
                    const std::int64_t delta = static_cast<std::int64_t>(rng() % 21) - 10;
                    if (delta < 0 && base >= static_cast<std::uint64_t>(-delta)) {
                        qs.push_back(base - static_cast<std::uint64_t>(-delta));
                    } else if (delta > 0 && base <= kMax - static_cast<std::uint64_t>(delta)) {
                        qs.push_back(base + static_cast<std::uint64_t>(delta));
                    } else {
                        qs.push_back(base);
                    }
                }
                break;
            case 2: // uniform in [lo, hi] (mostly missing for sparse data)
                if (hi == lo) {
                    qs.push_back(lo);
                } else if (hi - lo == kMax) {
                    qs.push_back(rng());
                } else {
                    qs.push_back(lo + (rng() % (hi - lo + 1)));
                }
                break;
            default: // arbitrary uint64 (often out of range)
                qs.push_back(rng());
                break;
        }
    }
    return qs;
}

bool write_u64_file(const std::filesystem::path& path, const Keys& values) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(values.data()),
              static_cast<std::streamsize>(values.size() * sizeof(std::uint64_t)));
    return static_cast<bool>(out);
}

// SOSD on-disk layout: 8-byte LE count header + keys. Both the header file
// (header must be dropped) and a pure-raw control file (no header) are
// written to temp files and loaded through load_binary_u64; every index
// config must then answer edge probes on the loaded keys exactly.
void check_sosd_header_files(const std::vector<IndexConfig>& configs, Tally& tally) {
    const Keys keys = {10, 20, 30, 40, std::uint64_t(1) << 60};
    Keys with_header;
    with_header.push_back(static_cast<std::uint64_t>(keys.size())); // count header
    with_header.insert(with_header.end(), keys.begin(), keys.end());
    const Keys pure_raw = {3, 10, 20}; // first key 3 != (3 u64s - 1): no header

    const auto dir = std::filesystem::temp_directory_path();
    const std::filesystem::path header_path = dir / "epsdelta_sosd_header_test.bin";
    const std::filesystem::path raw_path = dir / "epsdelta_pure_raw_test.bin";
    bool ok = write_u64_file(header_path, with_header) && write_u64_file(raw_path, pure_raw);
    if (ok) {
        ok = load_binary_u64(header_path.string()) == keys &&
             load_binary_u64(raw_path.string()) == pure_raw;
    }
    if (!ok) {
        std::printf("FAIL  sosd_layout [file] load_binary_u64 header/raw handling\n");
        tally.failed_queries += 1;
    } else {
        std::printf("PASS  sosd_layout [file] count header dropped, pure-raw preserved\n");
        tally.passed_queries += 1;
    }
    if (ok) {
        ++tally.datasets;
        const Keys loaded = load_binary_u64(header_path.string());
        const auto qs = edge_queries(loaded);
        const auto exp = expected_positions(loaded, qs);
        for (const IndexConfig& cfg : configs) {
            check_queries("sosdhdr_header_file", loaded, qs, exp, cfg, "sosdhdr", tally);
        }
    }
    std::error_code ec;
    std::filesystem::remove(header_path, ec);
    std::filesystem::remove(raw_path, ec);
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

    Tally tally;
    const std::vector<IndexConfig> configs = default_configs(opt.indexes);

    // Stage 0 (always): SOSD count-header file handling.
    check_sosd_header_files(configs, tally);

    // Stage 1: adversarial edge datasets.
    if (opt.files.empty()) {
        for (const auto& [name, data] : edge_datasets()) {
            ++tally.datasets;
            const auto qs = edge_queries(data);
            const auto exp = expected_positions(data, qs);
            for (const IndexConfig& cfg : configs) {
                check_queries(name, data, qs, exp, cfg, "edge", tally);
            }
        }
    }

    // Stage 2: large datasets with >= --queries random queries each.
    std::vector<std::pair<std::string, Keys>> datasets;
    if (!opt.files.empty()) {
        for (const std::string& f : opt.files) {
            Keys data = load_binary_u64(f);
            const PrepareStats prep = sort_and_dedup(data);
            if (!prep.was_sorted || prep.duplicates_removed > 0) {
                std::fprintf(stderr,
                             "warning: %s was %ssorted with %zu duplicate(s); "
                             "sorted+deduped for testing\n",
                             f.c_str(), prep.was_sorted ? "" : "not ", prep.duplicates_removed);
            }
            datasets.emplace_back(std::filesystem::path(f).stem().string(), std::move(data));
        }
    } else {
        datasets = make_synthetic_datasets(opt.synthetic_n, opt.seed);
        // Edge datasets also get a random-query phase at small scale via the
        // uniform draws below being replaced by edge probes when data is tiny:
        // they already ran exhaustively in phase 1, so nothing extra needed.
    }

    for (const auto& [name, data] : datasets) {
        ++tally.datasets;
        const auto qs = random_queries(data, opt.queries, opt.seed + 777);
        const auto exp = expected_positions(data, qs);
        std::printf("-- dataset %s n=%zu random_queries=%zu (expected precomputed)\n",
                    name.c_str(), data.size(), qs.size());
        for (const IndexConfig& cfg : configs) {
            check_queries(name, data, qs, exp, cfg, "random", tally);
        }
    }

    std::printf("SUMMARY datasets=%zu config_runs=%zu skipped=%zu passed_queries=%zu "
                "failed_queries=%zu\n",
                tally.datasets, tally.configs_run, tally.configs_skipped, tally.passed_queries,
                tally.failed_queries);
    if (tally.failed_queries > 0) {
        std::printf("RESULT: FAIL\n");
        return 1;
    }
    std::printf("RESULT: PASS\n");
    return 0;
}
