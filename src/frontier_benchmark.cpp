// epsdelta frontier harness: k-way MLP lookup sweep.
//
// One invocation loads one SOSD uint64 file (optional --n prefix), sorts and
// dedups it exactly like src/benchmark.cpp, builds the requested indexes, and
// measures lower_bound latency per lane under four execution shapes:
//
//   batch       plain for-loop over the query batch (the paper protocol)
//   serialized  explicit k-lane state machine, strict round-robin, one
//               dependent memory probe per lane per round
//   pipelined   same state machine, plus a software prefetch of each lane's
//               next dependent probe right after its current one
//   two-stage   model indexes only: stage 1 (model evaluation) for every lane
//               first, then stage 2 (bounded window search) round-robin. For
//               RMI stage 1 is a stepwise bucket search; the PGM wrapper's
//               stage 1 is a single opaque call (stage1_granularity records
//               which one you got).
//
// Every query result of every shape is compared against std::lower_bound on
// the deduped key array before timing counts; a mismatch aborts with exit 4
// after writing a receipt that records the mismatch.
//
// Quiet-host gate: refuses to time (exit 3, valid=false receipt) when the
// 1-min load average exceeds --max-load (default 2.0) or a foreign process is
// above --max-competitor-pct percent CPU. A fixed idle pointer-chase before
// and after the window bounds the absolute noise floor.
//
// Usage:
//   ./build/epsdelta_frontier --files <bin> --n 20000000
//     --indexes binary,eytzinger,tlx,pgm,rmi --k 1,2,4,8,16,32
//     --queries 100000 --reps 5 --warmup 1 --seed 42
//     --out results/frontier/<tag>.json --csv results/frontier/<tag>.csv
//
// Extra modes: --perf (hardware counters), --perf-probe (counter
// availability), --probe-memory (userspace latency/bandwidth proxies).
#include "binary_search_index.hpp"
#include "dataset.hpp"
#include "frontier/eytzinger.hpp"
#include "frontier/host_probe.hpp"
#include "frontier/stats.hpp"
#include "frontier/stepper.hpp"
#include "index_factory.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sched.h>

namespace {

using namespace epsdelta;
using namespace epsdelta::frontier;

// ---------------------------------------------------------------------------
// Shapes and canonical names
// ---------------------------------------------------------------------------
enum class Shape { Batch, Serialized, Pipelined, TwoStage };

const char* shape_name(Shape s) {
    switch (s) {
        case Shape::Batch: return "batch";
        case Shape::Serialized: return "serialized";
        case Shape::Pipelined: return "pipelined";
        case Shape::TwoStage: return "two-stage";
    }
    return "unknown";
}

bool parse_shape(const std::string& in, Shape* out) {
    if (in == "batch") { *out = Shape::Batch; return true; }
    if (in == "serialized") { *out = Shape::Serialized; return true; }
    if (in == "pipelined") { *out = Shape::Pipelined; return true; }
    if (in == "two-stage" || in == "two_stage") { *out = Shape::TwoStage; return true; }
    return false;
}

std::string iso_now() {
    const std::time_t t = std::time(nullptr);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return std::string(buf);
}

volatile std::size_t g_sink = 0;
inline void sink(std::size_t v) { g_sink = g_sink + (v & 0xffff); }

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------
struct Options {
    std::vector<std::string> files;
    std::size_t n_limit = 0;
    std::string indexes_csv = "binary,eytzinger,tlx,pgm,rmi";
    std::vector<std::size_t> ks{1, 2, 4, 8, 16, 32};
    std::size_t queries = 100000;
    std::size_t reps = 5;
    std::size_t warmup = 1;
    std::uint64_t seed = 42;
    std::string out = "results/frontier/receipt.json";
    std::string csv;
    std::string tag;
    std::vector<Shape> shapes{Shape::Batch, Shape::Serialized, Shape::Pipelined, Shape::TwoStage};
    std::vector<std::string> kinds{"existing", "missing"};
    double max_load = 2.0;
    double max_competitor_pct = 15.0;
    double iqr_max_rel = 0.25;
    int pin_core = -1;
    std::size_t pgm_eps = 64;
    std::size_t rmi_buckets = 1024;
    // perf mode
    bool plain_timer = false;
    bool perf = false;
    bool perf_inner = false;
    bool perf_probe = false;
    bool probe_memory = false;
    bool quiet = false;
    std::string perf_json_out;
    std::size_t perf_queries = 30000;
    std::size_t perf_iters = 5; // measured loop iterations in the counter run
    std::size_t perf_reps = 1;  // baseline/measure pairs per configuration
    std::vector<std::size_t> perf_ks{1, 16};
    std::vector<Shape> perf_shapes{Shape::Batch, Shape::Serialized};
    std::string perf_indexes_csv = "binary,eytzinger,tlx,rmi";
    std::vector<std::string> perf_kinds{"existing"};
};

void usage() {
    std::printf(
        "Usage: epsdelta_frontier --files <binary-u64...> [options]\n"
        "  --n N                     use first N keys (0 = all)\n"
        "  --indexes a,b,c           binary|eytzinger|tlx|pgm|rmi\n"
        "  --k a,b,c                 lane counts for the k-way sweep (default 1,2,4,8,16,32)\n"
        "  --shapes a,b,c            batch|serialized|pipelined|two-stage\n"
        "  --kinds a,b               existing|missing|uniform (default existing,missing)\n"
        "  --queries Q               queries per kind (default 100000)\n"
        "  --reps R                  repetition cycles, interleaved A/B/A/B (default 5)\n"
        "  --warmup W                warmup passes per config (default 1)\n"
        "  --seed S                  query seed (default 42)\n"
        "  --out FILE.json           receipt (metadata + records + summary)\n"
        "  --csv FILE.csv            flat per-rep CSV (optional)\n"
        "  --tag NAME                label stored in the receipt\n"
        "  --max-load X              refuse to time above this 1-min loadavg (default 2.0)\n"
        "  --max-competitor-pct X    refuse when a foreign process exceeds this pcpu (default 15)\n"
        "  --iqr-max-rel X           flag a group noisy above this relative IQR (default 0.25)\n"
        "  --pin-core C              sched_setaffinity to core C before timing\n"
        "  --plain-timer             serialized/pipelined/two-stage timer uses plain rdtsc (no lfence)\n"
        "  --pgm-eps E               PGM epsilon (default 64)\n"
        "  --rmi-buckets B           RMI buckets (default 1024)\n"
        "  --perf                    hardware-counter mode over the four main indexes\n"
        "  --perf-reps N             baseline/measure pairs per perf config (default 1)\n"
        "  --perf-probe              probe which counters this host exposes; write JSON\n"
        "  --probe-memory            userspace pointer-chase / footprint probes; write JSON\n"
        "  --quiet                   no progress on stderr\n");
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
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
            out.push_back(item);
        }
    }
    return out;
}

std::vector<std::size_t> parse_ks(const std::string& s, const char* flag) {
    std::vector<std::size_t> out;
    for (const std::string& tok : split_csv(s)) {
        const std::size_t v = parse_size(tok, flag);
        if (v == 0) {
            throw std::runtime_error(std::string(flag) + " entries must be > 0");
        }
        out.push_back(v);
    }
    if (out.empty()) {
        throw std::runtime_error(std::string(flag) + " is empty");
    }
    return out;
}

std::vector<Shape> parse_shapes(const std::string& s) {
    std::vector<Shape> out;
    for (const std::string& tok : split_csv(s)) {
        Shape sh;
        if (!parse_shape(tok, &sh)) {
            throw std::runtime_error("unknown shape: " + tok);
        }
        out.push_back(sh);
    }
    if (out.empty()) {
        throw std::runtime_error("--shapes is empty");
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
        } else if (a == "--files" || a == "--file") {
            while (i + 1 < args.size() && !args[i + 1].starts_with("--")) {
                opt.files.push_back(args[++i]);
            }
        } else if (a == "--n") {
            opt.n_limit = parse_size(next(), "--n");
        } else if (a == "--indexes") {
            opt.indexes_csv = next();
        } else if (a == "--k") {
            opt.ks = parse_ks(next(), "--k");
        } else if (a == "--shapes") {
            opt.shapes = parse_shapes(next());
        } else if (a == "--kinds") {
            opt.kinds = split_csv(next());
        } else if (a == "--queries") {
            opt.queries = parse_size(next(), "--queries");
        } else if (a == "--reps") {
            opt.reps = parse_size(next(), "--reps");
        } else if (a == "--warmup") {
            opt.warmup = parse_size(next(), "--warmup");
        } else if (a == "--seed") {
            opt.seed = static_cast<std::uint64_t>(parse_size(next(), "--seed"));
        } else if (a == "--out") {
            opt.out = next();
        } else if (a == "--csv") {
            opt.csv = next();
        } else if (a == "--tag") {
            opt.tag = next();
        } else if (a == "--max-load") {
            opt.max_load = std::stod(next());
        } else if (a == "--max-competitor-pct") {
            opt.max_competitor_pct = std::stod(next());
        } else if (a == "--iqr-max-rel") {
            opt.iqr_max_rel = std::stod(next());
        } else if (a == "--pin-core") {
            opt.pin_core = static_cast<int>(parse_size(next(), "--pin-core"));
        } else if (a == "--plain-timer") {
            opt.plain_timer = true;
        } else if (a == "--pgm-eps") {
            opt.pgm_eps = parse_size(next(), "--pgm-eps");
        } else if (a == "--rmi-buckets") {
            opt.rmi_buckets = parse_size(next(), "--rmi-buckets");
        } else if (a == "--perf") {
            opt.perf = true;
        } else if (a == "--perf-inner") {
            opt.perf_inner = true;
        } else if (a == "--perf-probe") {
            opt.perf_probe = true;
        } else if (a == "--probe-memory") {
            opt.probe_memory = true;
        } else if (a == "--quiet") {
            opt.quiet = true;
        } else if (a == "--perf-json-out") {
            opt.perf_json_out = next();
        } else if (a == "--perf-reps") {
            opt.perf_reps = parse_size(next(), "--perf-reps");
        } else if (a == "--perf-iters") {
            opt.perf_iters = parse_size(next(), "--perf-iters");
        } else if (a == "--perf-queries") {
            opt.perf_queries = parse_size(next(), "--perf-queries");
        } else if (a == "--perf-ks") {
            opt.perf_ks = parse_ks(next(), "--perf-ks");
        } else if (a == "--perf-shapes") {
            opt.perf_shapes = parse_shapes(next());
        } else if (a == "--perf-indexes") {
            opt.perf_indexes_csv = next();
        } else if (a == "--perf-kinds") {
            opt.perf_kinds = split_csv(next());
        } else if (!a.starts_with("-")) {
            opt.files.push_back(a);
        } else {
            throw std::runtime_error("unknown argument: " + a);
        }
    }
    if (opt.files.empty() && !opt.perf_probe && !opt.probe_memory) {
        throw std::runtime_error("no input files: pass --files <binary-u64...>");
    }
    if (opt.reps == 0 || opt.queries == 0) {
        throw std::runtime_error("--reps and --queries must be > 0");
    }
    return opt;
}

// ---------------------------------------------------------------------------
// Small JSON writer
// ---------------------------------------------------------------------------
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
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                    out += buf;
                } else {
                    out += ch;
                }
                break;
        }
    }
    return out;
}

std::string jnum(double v) {
    if (std::isnan(v) || std::isinf(v)) {
        return "null";
    }
    std::ostringstream oss;
    oss << std::setprecision(10) << v;
    return oss.str();
}

std::string jstr(const std::string& s) { return "\"" + json_escape(s) + "\""; }

std::string jbool(bool b) { return b ? "true" : "false"; }

// ---------------------------------------------------------------------------
// Host gate
// ---------------------------------------------------------------------------
struct Competitor {
    double pcpu = 0.0;
    std::string args;
};

struct CompetitorSnapshot {
    double max_pcpu = 0.0;
    std::string max_args;
    std::vector<Competitor> top;
};

CompetitorSnapshot snapshot_competitors() {
    CompetitorSnapshot snap;
    std::string out;
    (void)run_command("ps -eo pcpu=,pid=,args= --sort=-pcpu 2>/dev/null | head -n 16", &out);
    const pid_t self = getpid();
    const pid_t parent = getppid();
    std::stringstream ss(out);
    std::string line;
    while (std::getline(ss, line)) {
        double pcpu = 0.0;
        long pid = -1;
        std::istringstream ls(line);
        if (!(ls >> pcpu >> pid)) {
            continue;
        }
        std::string rest;
        std::getline(ls, rest);
        while (!rest.empty() && rest.front() == ' ') {
            rest.erase(rest.begin());
        }
        if (pid == static_cast<long>(self) || pid == static_cast<long>(parent) ||
            rest.starts_with("ps -eo") || rest.starts_with("grep") || rest.starts_with("head")) {
            continue;
        }
        if (rest.size() > 96) {
            rest = rest.substr(0, 96) + "...";
        }
        if (snap.top.size() < 5) {
            snap.top.push_back(Competitor{pcpu, rest});
        }
        if (pcpu > snap.max_pcpu) {
            snap.max_pcpu = pcpu;
            snap.max_args = rest;
        }
    }
    return snap;
}

struct Gate {
    LoadAvg load_before;
    LoadAvg load_after;
    std::string governor_before;
    std::string governor_after;
    FreqInfo freq_before;
    FreqInfo freq_after;
    double idle_before_ns = 0.0;
    double idle_after_ns = 0.0;
    CompetitorSnapshot competitors_before;
    bool ok = true;
    std::string reason;
};

// The harness itself runs one busy thread, which contributes about 1.0 to the
// 1-min load average once it has been running for a few seconds. The gate
// therefore compares the load *external* to this process:
//   effective = max(0, loadavg_1m - 1.0)
// Both the raw and the corrected values are recorded in the receipt.
double self_thread_correction() { return 1.0; }

double effective_load(const LoadAvg& la) {
    const double v = la.one - self_thread_correction();
    return v > 0.0 ? v : 0.0;
}

void gate_check(Gate& g, const Options& opt, const char* stage) {
    const LoadAvg la = (std::strcmp(stage, "before") == 0) ? g.load_before : g.load_after;
    const double eff = effective_load(la);
    if (eff > opt.max_load) {
        g.ok = false;
        g.reason = std::string("external loadavg_1m ") + jnum(eff) + " (raw " + jnum(la.one) +
                   " minus our one thread) > " + jnum(opt.max_load) + " at " + stage;
    }
    if (std::strcmp(stage, "before") == 0 &&
        g.competitors_before.max_pcpu > opt.max_competitor_pct) {
        g.ok = false;
        g.reason = "competitor " + jnum(g.competitors_before.max_pcpu) + "% > " +
                   jnum(opt.max_competitor_pct) + "%: " + g.competitors_before.max_args;
    }
}

// ---------------------------------------------------------------------------
// Query kinds
// ---------------------------------------------------------------------------
struct QueryKind {
    std::string name;
    Keys keys;
};

std::vector<QueryKind> build_query_kinds(const Options& opt, const Keys& data) {
    std::vector<QueryKind> out;
    const QuerySets qs = generate_queries(data, opt.queries, opt.seed);
    for (const std::string& kind : opt.kinds) {
        if (kind == "existing") {
            out.push_back(QueryKind{"existing", qs.existing});
        } else if (kind == "missing") {
            out.push_back(QueryKind{"missing", qs.missing});
        } else if (kind == "uniform") {
            Keys u;
            u.reserve(opt.queries);
            std::uint64_t x = opt.seed * 6364136223846793005ULL + 1442695040888963407ULL;
            const std::uint64_t lo_key = data.empty() ? 0 : data.front();
            const std::uint64_t hi_key = data.empty() ? 0 : data.back();
            const std::uint64_t span = hi_key - lo_key;
            for (std::size_t i = 0; i < opt.queries; ++i) {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                u.push_back(lo_key + (span == 0 ? 0 : x % (span + 1)));
            }
            std::sort(u.begin(), u.end());
            out.push_back(QueryKind{"uniform", u});
        } else {
            throw std::runtime_error("unknown query kind: " + kind);
        }
    }
    return out;
}

// Reads only the first n keys of a binary SOSD/raw uint64 file. The canonical
// datasets are sorted, so the first n keys of the file are exactly the prefix
// the benchmark would have taken after its own sort+dedup. If the prefix is
// not non-decreasing we fall back to the full load so semantics never change.
struct PrefixLoad {
    Keys keys;
    bool prefix_fast_path = false;
};

PrefixLoad load_prefix(const std::string& path, std::size_t n_limit) {
    PrefixLoad out;
    if (n_limit == 0) {
        out.keys = load_binary_u64(path);
        return out;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open dataset: " + path);
    }
    std::uint64_t header = 0;
    in.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!in) {
        throw std::runtime_error("short dataset file: " + path);
    }
    std::error_code ec;
    const std::uintmax_t bytes = std::filesystem::file_size(path, ec);
    bool has_header = false;
    std::uint64_t count = 0;
    if (!ec && bytes % sizeof(std::uint64_t) == 0 && bytes / sizeof(std::uint64_t) >= 2 &&
        header == bytes / sizeof(std::uint64_t) - 1) {
        has_header = true;
        count = header;
    } else {
        count = static_cast<std::uint64_t>(bytes / sizeof(std::uint64_t));
        in.seekg(0, std::ios::beg);
    }
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(count, n_limit));
    out.keys.resize(want);
    if (want > 0) {
        in.read(reinterpret_cast<char*>(out.keys.data()),
                static_cast<std::streamsize>(want * sizeof(std::uint64_t)));
        if (static_cast<std::size_t>(in.gcount()) != want * sizeof(std::uint64_t)) {
            throw std::runtime_error("short read on dataset prefix: " + path);
        }
    }
    if (!std::is_sorted(out.keys.begin(), out.keys.end())) {
        out.keys = load_binary_u64(path);
        return out;
    }
    out.prefix_fast_path = true;
    (void)has_header;
    return out;
}

std::vector<std::size_t> oracle_positions(const Keys& data, const Keys& queries) {
    std::vector<std::size_t> expected;
    expected.reserve(queries.size());
    for (std::uint64_t q : queries) {
        expected.push_back(static_cast<std::size_t>(
            std::lower_bound(data.begin(), data.end(), q) - data.begin()));
    }
    return expected;
}

// ---------------------------------------------------------------------------
// Engines
// ---------------------------------------------------------------------------
struct RunResult {
    LatStats stats;
    double wall_ns = 0.0;
    double throughput = 0.0;
    std::size_t fallbacks = 0;
    std::size_t probes = 0;
};

void finish_result(RunResult& r, std::vector<double>& lat, double wall_ns, std::size_t nq) {
    r.wall_ns = wall_ns;
    r.stats = summarize(lat);
    r.throughput = wall_ns > 0.0 ? static_cast<double>(nq) / wall_ns : 0.0;
}

RunResult run_batch_shape(const IIndex& ix, const Keys& q, double ns_per_tick) {
    RunResult r;
    std::vector<double> lat;
    lat.reserve(q.size());
    std::size_t acc = 0;
    const auto w0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < q.size(); ++i) {
        const std::uint64_t t0 = read_timer();
        const std::size_t pos = ix.lower_bound(q[i]);
        const std::uint64_t t1 = read_timer();
        acc += pos;
        lat.push_back(static_cast<double>(t1 - t0) * ns_per_tick);
    }
    const auto w1 = std::chrono::steady_clock::now();
    sink(acc);
    r.probes = q.size();
    finish_result(r, lat, std::chrono::duration<double, std::nano>(w1 - w0).count(), q.size());
    return r;
}

// Null stepper: same kernel shape, no memory dependencies. Its per-lane
// "latency" is the timer and loop floor added to every real sample.
struct NullStepper {
    struct State {
        std::size_t steps = 0;
        bool done = false;
        std::size_t value = 0;
    };
    static constexpr bool kTwoStage = false;
    static constexpr const char* kStage1Granularity = "none";
    State begin(std::uint64_t key) const {
        State s;
        s.value = key & 1;
        return s;
    }
    bool advance(State& s, std::uint64_t key) const {
        s.steps += 1 + (key & 1);
        if (s.steps >= 12) {
            s.done = true;
            return true;
        }
        return false;
    }
    void prefetch_next(const State&) const {}
    bool in_stage1(const State&) const { return false; }
    bool fell_back(const State&) const { return false; }
};

template <class Stepper, bool Fenced = true>
RunResult run_kway_shape(const Stepper& st, Shape shape, std::size_t k, const Keys& q,
                         double ns_per_tick) {
    RunResult r;
    std::vector<double> lat;
    lat.reserve(q.size());
    std::vector<typename Stepper::State> states(k);
    std::vector<std::uint64_t> t0(k);
    std::vector<char> active(k, 0);
    const bool two_stage = shape == Shape::TwoStage;
    const bool pipelined = shape == Shape::Pipelined;
    const auto w0 = std::chrono::steady_clock::now();
    std::size_t i = 0;
    while (i < q.size()) {
        const std::size_t g = std::min(k, q.size() - i);
        std::size_t live = 0;
        for (std::size_t l = 0; l < g; ++l) {
            t0[l] = Fenced ? read_timer() : read_timer_plain();
            states[l] = st.begin(q[i + l]);
            if (two_stage) {
                while (!states[l].done && st.in_stage1(states[l])) {
                    (void)st.advance(states[l], q[i + l]);
                    ++r.probes;
                }
            } else if (pipelined && !states[l].done) {
                st.prefetch_next(states[l]);
            }
            if (states[l].done) {
                const std::uint64_t t1 = Fenced ? read_timer() : read_timer_plain();
                lat.push_back(static_cast<double>(t1 - t0[l]) * ns_per_tick);
                if (st.fell_back(states[l])) {
                    ++r.fallbacks;
                }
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
                    const std::uint64_t t1 = Fenced ? read_timer() : read_timer_plain();
                    lat.push_back(static_cast<double>(t1 - t0[l]) * ns_per_tick);
                    if (st.fell_back(states[l])) {
                        ++r.fallbacks;
                    }
                    active[l] = 0;
                    --live;
                } else if (pipelined) {
                    st.prefetch_next(states[l]);
                }
            }
        }
        i += g;
    }
    const auto w1 = std::chrono::steady_clock::now();
    sink(lat.size());
    finish_result(r, lat, std::chrono::duration<double, std::nano>(w1 - w0).count(), q.size());
    return r;
}

// Sequential stepper pass used only for the oracle gate (no timing).
template <class Stepper>
std::size_t verify_stepper(const Stepper& st, const Keys& q, const std::vector<std::size_t>& expected,
                           std::size_t* first_bad) {
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < q.size(); ++i) {
        typename Stepper::State s = st.begin(q[i]);
        while (!s.done) {
            (void)st.advance(s, q[i]);
        }
        if (s.value != expected[i]) {
            if (mismatches == 0 && first_bad != nullptr) {
                *first_bad = i;
            }
            ++mismatches;
        }
    }
    return mismatches;
}

// ---------------------------------------------------------------------------
// Built index registry
// ---------------------------------------------------------------------------
enum class IndexKind { Binary, Eytzinger, Tlx, Pgm, Rmi };

IndexKind kind_of(const std::string& name) {
    if (name == "binary") return IndexKind::Binary;
    if (name == "eytzinger") return IndexKind::Eytzinger;
    if (name == "tlx" || name == "tlx_btree") return IndexKind::Tlx;
    if (name == "pgm") return IndexKind::Pgm;
    if (name == "rmi") return IndexKind::Rmi;
    throw std::runtime_error("unknown index: " + name);
}

std::string kind_name(IndexKind k) {
    switch (k) {
        case IndexKind::Binary: return "binary";
        case IndexKind::Eytzinger: return "eytzinger";
        case IndexKind::Tlx: return "tlx";
        case IndexKind::Pgm: return "pgm";
        case IndexKind::Rmi: return "rmi";
    }
    return "?";
}

struct BuiltIndex {
    IndexKind kind = IndexKind::Binary;
    const Keys* data = nullptr; // the sorted key array the index was built on
    std::string name;
    std::string label;
    std::unique_ptr<IIndex> index;
    const EytzingerIndex* eytz = nullptr;
    const PGMIndexWrapper* pgm = nullptr;
    const TwoStageRMI* rmi = nullptr;
    double build_ms = 0.0;
    std::size_t total_bytes = 0;
    std::size_t index_only_bytes = 0;
    bool stepper_ok = true;
};

BuiltIndex build_one(IndexKind kind, const Options& opt, const Keys& data) {
    BuiltIndex b;
    b.kind = kind;
    b.data = &data;
    b.name = kind_name(kind);
    const auto t0 = std::chrono::steady_clock::now();
    switch (kind) {
        case IndexKind::Binary: {
            auto ix = std::make_unique<BinarySearchIndex>();
            ix->build(data);
            b.index = std::move(ix);
            break;
        }
        case IndexKind::Eytzinger: {
            auto ix = std::make_unique<EytzingerIndex>();
            ix->build(data);
            b.eytz = ix.get();
            b.index = std::move(ix);
            break;
        }
        case IndexKind::Tlx: {
            IndexConfig cfg;
            cfg.name = "tlx";
            auto ix = make_index(cfg);
            if (!ix) {
                throw std::runtime_error("tlx not compiled in");
            }
            ix->build(data);
            b.index = std::move(ix);
            b.stepper_ok = false; // TLX exposes no inspectable search state
            break;
        }
        case IndexKind::Pgm: {
            auto ix = std::make_unique<PGMIndexWrapper>(opt.pgm_eps);
            ix->build(data);
            b.pgm = ix.get();
            b.index = std::move(ix);
            break;
        }
        case IndexKind::Rmi: {
            auto ix = std::make_unique<TwoStageRMI>(
                TwoStageRMI::Params{opt.rmi_buckets, LastMileMode::Binary});
            ix->build(data);
            b.rmi = ix.get();
            b.index = std::move(ix);
            break;
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    b.build_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    b.total_bytes = b.index->total_bytes();
    b.index_only_bytes = b.index->index_only_bytes();
    IndexConfig cfg;
    cfg.name = b.name == "eytzinger" ? "binary" : b.name;
    cfg.pgm_epsilon = opt.pgm_eps;
    cfg.rmi_buckets = opt.rmi_buckets;
    b.label = b.name;
    if (kind == IndexKind::Pgm && b.pgm != nullptr) {
        b.label = "pgm(eps=" + std::to_string(b.pgm->actual_epsilon()) + ")";
    } else if (kind == IndexKind::Rmi) {
        b.label = "rmi(b=" + std::to_string(opt.rmi_buckets) + ",binary)";
    }
    return b;
}

// Runs one (shape, k) measurement, dispatching on the concrete index type so
// the steppers stay inlined.
template <bool Fenced>
RunResult run_one_impl(const BuiltIndex& b, Shape shape, std::size_t k, const Keys& q,
                       double ns_per_tick) {
    if (shape == Shape::Batch) {
        return run_batch_shape(*b.index, q, ns_per_tick);
    }
    switch (b.kind) {
        case IndexKind::Binary: {
            const BinaryStepper st(*b.data);
            return run_kway_shape<BinaryStepper, Fenced>(st, shape, k, q, ns_per_tick);
        }
        case IndexKind::Eytzinger: {
            const EytzingerStepper st(*b.eytz);
            return run_kway_shape<EytzingerStepper, Fenced>(st, shape, k, q, ns_per_tick);
        }
        case IndexKind::Pgm: {
            const PgmStepper st(*b.pgm);
            return run_kway_shape<PgmStepper, Fenced>(st, shape, k, q, ns_per_tick);
        }
        case IndexKind::Rmi: {
            const RmiStepper st(*b.rmi);
            return run_kway_shape<RmiStepper, Fenced>(st, shape, k, q, ns_per_tick);
        }
        case IndexKind::Tlx:
            break;
    }
    throw std::runtime_error("no stepper for index " + b.name);
}

RunResult run_one(const BuiltIndex& b, Shape shape, std::size_t k, const Keys& q,
                  double ns_per_tick, bool plain_timer = false) {
    if (plain_timer) {
        return run_one_impl<false>(b, shape, k, q, ns_per_tick);
    }
    return run_one_impl<true>(b, shape, k, q, ns_per_tick);
}

bool shape_supported(const BuiltIndex& b, Shape shape) {
    if (shape == Shape::Batch) {
        return true;
    }
    if (!b.stepper_ok) {
        return false;
    }
    if (shape == Shape::TwoStage) {
        switch (b.kind) {
            case IndexKind::Pgm:
            case IndexKind::Rmi:
                return true;
            default:
                return false;
        }
    }
    return true;
}

std::string stage1_granularity(const BuiltIndex& b) {
    switch (b.kind) {
        case IndexKind::Pgm: return PgmStepper::kStage1Granularity;
        case IndexKind::Rmi: return RmiStepper::kStage1Granularity;
        default: return "none";
    }
}

// Oracle gate over every requested shape/index combination.
struct OracleReport {
    std::size_t checked = 0;
    std::size_t mismatches = 0;
    std::string first_failure;
    bool batch_checked = false;
};

void verify_all(const BuiltIndex& b, const QueryKind& qk,
                const std::vector<std::size_t>& expected, OracleReport* rep) {
    std::size_t first_bad = 0;
    // Batch path (the wrapper itself).
    for (std::size_t i = 0; i < qk.keys.size(); ++i) {
        if (b.index->lower_bound(qk.keys[i]) != expected[i]) {
            if (rep->mismatches == 0) {
                rep->first_failure = "batch " + b.name + " " + qk.name + " at i=" +
                                     std::to_string(i) + " got " +
                                     std::to_string(b.index->lower_bound(qk.keys[i])) +
                                     " want " + std::to_string(expected[i]);
            }
            ++rep->mismatches;
        }
    }
    rep->checked += qk.keys.size();
    rep->batch_checked = true;
    if (!b.stepper_ok) {
        return;
    }
    // Stepper paths: serialized k=1 covers every probe the other shapes use.
    std::size_t m = 0;
    switch (b.kind) {
        case IndexKind::Binary: {
            const BinaryStepper st(*b.data);
            m = verify_stepper(st, qk.keys, expected, &first_bad);
            break;
        }
        case IndexKind::Eytzinger: {
            const EytzingerStepper st(*b.eytz);
            m = verify_stepper(st, qk.keys, expected, &first_bad);
            break;
        }
        case IndexKind::Pgm: {
            const PgmStepper st(*b.pgm);
            m = verify_stepper(st, qk.keys, expected, &first_bad);
            break;
        }
        case IndexKind::Rmi: {
            const RmiStepper st(*b.rmi);
            m = verify_stepper(st, qk.keys, expected, &first_bad);
            break;
        }
        case IndexKind::Tlx:
            break;
    }
    rep->checked += qk.keys.size();
    if (m > 0) {
        if (rep->mismatches == 0) {
            rep->first_failure = "stepper " + b.name + " " + qk.name + " at i=" +
                                 std::to_string(first_bad) + " (" + std::to_string(m) +
                                 " mismatches)";
        }
        rep->mismatches += m;
    }
}

// ---------------------------------------------------------------------------
// Records and summary
// ---------------------------------------------------------------------------
struct Record {
    std::string dataset;
    std::size_t n = 0;
    std::string index;
    std::string label;
    std::string shape;
    std::size_t k = 1;
    std::string kind;
    std::size_t rep = 0;
    RunResult run;
    double null_overhead_ns = 0.0;
    double stage1_probes_ratio = 0.0;
};

struct GroupKey {
    std::string dataset;
    std::string index;
    std::string shape;
    std::size_t k = 0;
    std::string kind;
    bool operator<(const GroupKey& o) const {
        if (dataset != o.dataset) return dataset < o.dataset;
        if (index != o.index) return index < o.index;
        if (kind != o.kind) return kind < o.kind;
        if (k != o.k) return k < o.k;
        return shape < o.shape;
    }
};

struct GroupSummary {
    GroupKey key;
    std::size_t reps = 0;
    SpreadStats mean_ns;
    SpreadStats p50_ns;
    SpreadStats p99_ns;
    double median_p95 = 0.0;
    double median_min = 0.0;
    double median_max = 0.0;
    double median_throughput = 0.0;
    double iqr_rel = 0.0;
    bool noisy = false;
    double ratio_to_batch = 1.0;
    std::size_t fallbacks = 0;
};

void ensure_parent_dir(const std::string& path) {
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
}

void write_json_receipt(const std::string& path, const Options& opt, const Gate& gate,
                        const std::string& dataset, std::size_t n, const std::string& git_sha,
                        const std::string& git_branch, const TimerCalib& calib,
                        const std::vector<BuiltIndex>& built, std::size_t null_batch_ns,
                        const std::vector<std::pair<std::size_t, double>>& null_kway,
                        const OracleReport& oracle, bool valid, const std::string& invalid_reason,
                        const std::vector<Record>& records, const std::vector<GroupSummary>& groups);

// per-rep CSV row
void write_csv(const std::string& path, const std::vector<Record>& records) {
    if (path.empty()) {
        return;
    }
    ensure_parent_dir(path);
    std::error_code ec;
    const bool fresh = !std::filesystem::exists(path, ec) ||
                       std::filesystem::file_size(path, ec) == 0;
    std::ofstream out(path, std::ios::app);
    if (!out) {
        throw std::runtime_error("cannot open CSV: " + path);
    }
    if (fresh) {
        out << "dataset,n,index,label,k,kind,shape,rep,count,mean_ns,p50_ns,p95_ns,p99_ns,"
               "min_ns,max_ns,wall_ns,throughput_q_per_ns,fallbacks,probes,null_overhead_ns\n";
    }
    for (const Record& r : records) {
        out << r.dataset << ',' << r.n << ',' << r.index << ',' << r.label << ',' << r.k << ','
            << r.kind << ',' << r.shape << ',' << r.rep << ',' << r.run.stats.count << ','
            << jnum(r.run.stats.mean) << ',' << jnum(r.run.stats.p50) << ','
            << jnum(r.run.stats.p95) << ',' << jnum(r.run.stats.p99) << ','
            << jnum(r.run.stats.min) << ',' << jnum(r.run.stats.max) << ','
            << jnum(r.run.wall_ns) << ',' << jnum(r.run.throughput) << ',' << r.run.fallbacks
            << ',' << r.run.probes << ',' << jnum(r.null_overhead_ns) << '\n';
    }
}

std::vector<GroupSummary> summarize_groups(const std::vector<Record>& records, double iqr_max_rel) {
    std::vector<GroupKey> keys;
    for (const Record& r : records) {
        keys.push_back(GroupKey{r.dataset, r.index, r.shape, r.k, r.kind});
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end(), [](const GroupKey& a, const GroupKey& b) {
                   return !(a < b) && !(b < a);
               }),
               keys.end());
    std::vector<GroupSummary> out;
    for (const GroupKey& key : keys) {
        std::vector<double> means, p50s, p99s, p95s, mins, maxs, tput;
        std::size_t fallbacks = 0;
        for (const Record& r : records) {
            if (r.dataset == key.dataset && r.index == key.index && r.shape == key.shape &&
                r.k == key.k && r.kind == key.kind) {
                means.push_back(r.run.stats.mean);
                p50s.push_back(r.run.stats.p50);
                p99s.push_back(r.run.stats.p99);
                p95s.push_back(r.run.stats.p95);
                mins.push_back(r.run.stats.min);
                maxs.push_back(r.run.stats.max);
                tput.push_back(r.run.throughput);
                fallbacks += r.run.fallbacks;
            }
        }
        GroupSummary g;
        g.key = key;
        g.reps = means.size();
        g.mean_ns = spread(means);
        g.p50_ns = spread(p50s);
        g.p99_ns = spread(p99s);
        g.median_p95 = spread(p95s).median;
        g.median_min = spread(mins).median;
        g.median_max = spread(maxs).median;
        g.median_throughput = spread(tput).median;
        g.fallbacks = fallbacks;
        g.iqr_rel = g.mean_ns.median > 0.0 ? g.mean_ns.iqr / g.mean_ns.median : 0.0;
        g.noisy = g.reps > 1 && g.iqr_rel > iqr_max_rel;
        out.push_back(g);
    }
    // Ratio to the same-k batch group.
    for (GroupSummary& g : out) {
        if (g.key.shape == "batch") {
            g.ratio_to_batch = 1.0;
            continue;
        }
        for (const GroupSummary& b : out) {
            if (b.key.dataset == g.key.dataset && b.key.index == g.key.index &&
                b.key.kind == g.key.kind && b.key.k == g.key.k && b.key.shape == "batch" &&
                b.mean_ns.median > 0.0) {
                g.ratio_to_batch = g.mean_ns.median / b.mean_ns.median;
                break;
            }
        }
    }
    return out;
}

} // namespace

// The receipt writer needs the namespace types; it lives in this TU.
namespace {

void write_json_receipt(const std::string& path, const Options& opt, const Gate& gate,
                        const std::string& dataset, std::size_t n, const std::string& git_sha,
                        const std::string& git_branch, const TimerCalib& calib,
                        const std::vector<BuiltIndex>& built, std::size_t null_batch_ns,
                        const std::vector<std::pair<std::size_t, double>>& null_kway,
                        const OracleReport& oracle, bool valid, const std::string& invalid_reason,
                        const std::vector<Record>& records, const std::vector<GroupSummary>& groups) {
    ensure_parent_dir(path);
    std::ofstream out(path);
    if (!out) {
        throw std::runtime_error("cannot open receipt: " + path);
    }
    out << "{\n";
    out << "  \"schema\": \"epsdelta.frontier.harness/1\",\n";
    out << "  \"tag\": " << jstr(opt.tag) << ",\n";
    out << "  \"metadata\": {\n";
    out << "    \"git_sha\": " << jstr(git_sha) << ",\n";
    out << "    \"git_branch\": " << jstr(git_branch) << ",\n";
    out << "    \"timestamp\": " << jstr(iso_now()) << ",\n";
    out << "    \"hostname\": " << jstr(read_hostname()) << ",\n";
    out << "    \"nproc\": " << std::thread::hardware_concurrency() << ",\n";
    out << "    \"dataset\": " << jstr(dataset) << ",\n";
    out << "    \"n\": " << n << ",\n";
    out << "    \"seed\": " << opt.seed << ",\n";
    out << "    \"queries_per_kind\": " << opt.queries << ",\n";
    out << "    \"reps\": " << opt.reps << ",\n";
    out << "    \"warmup\": " << opt.warmup << ",\n";
    out << "    \"ks\": [";
    for (std::size_t i = 0; i < opt.ks.size(); ++i) {
        out << (i ? "," : "") << opt.ks[i];
    }
    out << "],\n";
    out << "    \"shapes\": [";
    for (std::size_t i = 0; i < opt.shapes.size(); ++i) {
        out << (i ? "," : "") << jstr(shape_name(opt.shapes[i]));
    }
    out << "],\n";
    out << "    \"kinds\": [";
    for (std::size_t i = 0; i < opt.kinds.size(); ++i) {
        out << (i ? "," : "") << jstr(opt.kinds[i]);
    }
    out << "],\n";
    out << "    \"timer\": " << jstr(calib.is_tsc ? (opt.plain_timer ? "rdtsc" : "lfence+rdtsc") : "steady_clock") << ",\n";
    out << "    \"ns_per_tick\": " << jnum(calib.ns_per_tick) << ",\n";
    out << "    \"tsc_ghz\": " << jnum(calib.tsc_ghz) << ",\n";
    out << "    \"null_overhead_ns\": {\"batch\": " << jnum(static_cast<double>(null_batch_ns))
        << ", \"kway\": {";
    for (std::size_t i = 0; i < null_kway.size(); ++i) {
        out << (i ? ", " : "") << "\"" << null_kway[i].first << "\": " << jnum(null_kway[i].second);
    }
    out << "}},\n";
    out << "    \"idle_floor_ns_per_access\": {\"before\": " << jnum(gate.idle_before_ns)
        << ", \"after\": " << jnum(gate.idle_after_ns) << "},\n";
    out << "    \"loadavg_before\": " << jstr(gate.load_before.raw) << ",\n";
    out << "    \"loadavg_after\": " << jstr(gate.load_after.raw) << ",\n";
    out << "    \"loadavg_1m_before\": " << jnum(gate.load_before.one) << ",\n";
    out << "    \"loadavg_1m_after\": " << jnum(gate.load_after.one) << ",\n";
    out << "    \"loadavg_1m_effective_before\": " << jnum(effective_load(gate.load_before))
        << ",\n";
    out << "    \"loadavg_1m_effective_after\": " << jnum(effective_load(gate.load_after))
        << ",\n";
    out << "    \"self_thread_correction\": " << jnum(self_thread_correction()) << ",\n";
    out << "    \"max_load_threshold\": " << jnum(opt.max_load) << ",\n";
    out << "    \"max_competitor_pct_threshold\": " << jnum(opt.max_competitor_pct) << ",\n";
    out << "    \"max_competitor_pcpu_before\": " << jnum(gate.competitors_before.max_pcpu)
        << ",\n";
    out << "    \"max_competitor_args_before\": " << jstr(gate.competitors_before.max_args) << ",\n";
    out << "    \"competitors_before\": [";
    for (std::size_t i = 0; i < gate.competitors_before.top.size(); ++i) {
        out << (i ? ", " : "") << "{\"pcpu\": " << jnum(gate.competitors_before.top[i].pcpu)
            << ", \"args\": " << jstr(gate.competitors_before.top[i].args) << "}";
    }
    out << "],\n";
    out << "    \"governor_before\": " << jstr(gate.governor_before) << ",\n";
    out << "    \"governor_after\": " << jstr(gate.governor_after) << ",\n";
    out << "    \"epp_before\": " << jstr(read_epp()) << ",\n";
    out << "    \"freq_khz_before\": {\"min\": " << gate.freq_before.min_khz
        << ", \"max\": " << gate.freq_before.max_khz
        << ", \"mean\": " << jnum(gate.freq_before.mean_khz) << "},\n";
    out << "    \"freq_khz_after\": {\"min\": " << gate.freq_after.min_khz
        << ", \"max\": " << gate.freq_after.max_khz
        << ", \"mean\": " << jnum(gate.freq_after.mean_khz) << "},\n";
    out << "    \"pinned_cpu\": " << opt.pin_core << ",\n";
    out << "    \"oracle_checked\": " << oracle.checked << ",\n";
    out << "    \"oracle_mismatches\": " << oracle.mismatches << ",\n";
    out << "    \"oracle_first_failure\": " << jstr(oracle.first_failure) << ",\n";
    out << "    \"valid\": " << jbool(valid) << ",\n";
    out << "    \"invalid_reason\": " << jstr(invalid_reason) << ",\n";
    out << "    \"indexes\": [";
    for (std::size_t i = 0; i < built.size(); ++i) {
        const BuiltIndex& b = built[i];
        out << (i ? ", " : "") << "{\"index\": " << jstr(b.name) << ", \"label\": "
            << jstr(b.label) << ", \"build_ms\": " << jnum(b.build_ms)
            << ", \"total_bytes\": " << b.total_bytes
            << ", \"index_only_bytes\": " << b.index_only_bytes
            << ", \"stage1_granularity\": " << jstr(stage1_granularity(b))
            << ", \"stepper\": " << jbool(b.stepper_ok) << "}";
    }
    out << "]\n";
    out << "  },\n";
    out << "  \"records\": [\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        const Record& r = records[i];
        out << "    {\"dataset\": " << jstr(r.dataset) << ", \"n\": " << r.n
            << ", \"index\": " << jstr(r.index) << ", \"label\": " << jstr(r.label)
            << ", \"k\": " << r.k << ", \"kind\": " << jstr(r.kind)
            << ", \"shape\": " << jstr(r.shape) << ", \"rep\": " << r.rep
            << ", \"count\": " << r.run.stats.count << ", \"mean_ns\": " << jnum(r.run.stats.mean)
            << ", \"p50_ns\": " << jnum(r.run.stats.p50)
            << ", \"p95_ns\": " << jnum(r.run.stats.p95)
            << ", \"p99_ns\": " << jnum(r.run.stats.p99)
            << ", \"min_ns\": " << jnum(r.run.stats.min)
            << ", \"max_ns\": " << jnum(r.run.stats.max)
            << ", \"wall_ns\": " << jnum(r.run.wall_ns)
            << ", \"throughput_q_per_ns\": " << jnum(r.run.throughput)
            << ", \"fallbacks\": " << r.run.fallbacks
            << ", \"probes\": " << r.run.probes
            << ", \"null_overhead_ns\": " << jnum(r.null_overhead_ns) << "}";
        out << (i + 1 < records.size() ? ",\n" : "\n");
    }
    out << "  ],\n";
    out << "  \"summary\": [\n";
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const GroupSummary& g = groups[i];
        out << "    {\"dataset\": " << jstr(g.key.dataset) << ", \"index\": " << jstr(g.key.index)
            << ", \"k\": " << g.key.k << ", \"kind\": " << jstr(g.key.kind)
            << ", \"shape\": " << jstr(g.key.shape) << ", \"reps\": " << g.reps
            << ", \"mean_ns_median\": " << jnum(g.mean_ns.median)
            << ", \"mean_ns_q1\": " << jnum(g.mean_ns.q1)
            << ", \"mean_ns_q3\": " << jnum(g.mean_ns.q3)
            << ", \"mean_ns_iqr\": " << jnum(g.mean_ns.iqr)
            << ", \"mean_ns_min\": " << jnum(g.mean_ns.min)
            << ", \"mean_ns_max\": " << jnum(g.mean_ns.max)
            << ", \"p50_ns_median\": " << jnum(g.p50_ns.median)
            << ", \"p95_ns_median\": " << jnum(g.median_p95)
            << ", \"p99_ns_median\": " << jnum(g.p99_ns.median)
            << ", \"min_ns_median\": " << jnum(g.median_min)
            << ", \"max_ns_median\": " << jnum(g.median_max)
            << ", \"throughput_q_per_ns_median\": " << jnum(g.median_throughput)
            << ", \"iqr_rel\": " << jnum(g.iqr_rel)
            << ", \"noisy\": " << jbool(g.noisy)
            << ", \"ratio_to_batch\": " << jnum(g.ratio_to_batch)
            << ", \"fallbacks\": " << g.fallbacks << "}";
        out << (i + 1 < groups.size() ? ",\n" : "\n");
    }
    out << "  ]\n";
    out << "}\n";
}

} // namespace

namespace {

// ---------------------------------------------------------------------------
// CPU pinning
// ---------------------------------------------------------------------------
void pin_to_core(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        std::fprintf(stderr, "warning: sched_setaffinity(cpu %d) failed\n", cpu);
    }
}

// Null index: replicating the virtual call shape of a batch lookup without
// any memory dependency, for the batch timer floor.
class NullIndex final : public IIndex {
public:
    void build(const std::vector<std::uint64_t>&) override {}
    std::size_t lower_bound(std::uint64_t key) const override { return static_cast<std::size_t>(key & 1); }
    std::size_t size_bytes() const override { return 0; }
    std::size_t data_bytes() const override { return 0; }
    std::size_t element_count() const override { return 0; }
    std::string name() const override { return "null"; }
};

// ---------------------------------------------------------------------------
// Sweep driver
// ---------------------------------------------------------------------------
struct PerDatasetOutcome {
    std::size_t oracle_checked = 0;
    std::size_t oracle_mismatches = 0;
    std::string first_failure;
};

int run_sweep(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    Gate gate;
    gate.governor_before = read_governor();
    gate.freq_before = read_freqs();
    gate.load_before = read_loadavg();
    gate.competitors_before = snapshot_competitors();
    gate.idle_before_ns = idle_null_floor_ns(calib);
    gate_check(gate, opt, "before");
    const std::string git_sha = git_field("HEAD");
    const std::string git_branch = git_field("--abbrev-ref HEAD");

    if (!gate.ok) {
        std::fprintf(stderr, "gate: REFUSING to time: %s\n", gate.reason.c_str());
        std::vector<BuiltIndex> none;
        std::vector<Record> no_records;
        std::vector<GroupSummary> no_groups;
        const std::string ds = opt.files.empty()
                                   ? std::string("none")
                                   : std::filesystem::path(opt.files.front()).stem().string();
        write_json_receipt(opt.out, opt, gate, ds, 0, git_sha, git_branch, calib, none, 0, {},
                           OracleReport{}, false, gate.reason, no_records, no_groups);
        return 3;
    }

    // Timer floors: batch shape, and the k-way kernel at every k.
    const std::size_t floor_queries = std::min<std::size_t>(opt.queries, 20000);
    Keys floor_q(floor_queries);
    for (std::size_t i = 0; i < floor_queries; ++i) {
        floor_q[i] = i * 2654435761ULL;
    }
    NullIndex null_index;
    const RunResult null_batch = run_batch_shape(null_index, floor_q, calib.ns_per_tick);
    std::vector<std::pair<std::size_t, double>> null_kway;
    for (std::size_t k : opt.ks) {
        const RunResult nr = run_kway_shape(NullStepper{}, Shape::Serialized, k, floor_q,
                                           calib.ns_per_tick);
        null_kway.emplace_back(k, nr.stats.mean);
    }

    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        PrefixLoad pl = load_prefix(file, opt.n_limit);
        Keys loaded = std::move(pl.keys);
        const PrepareStats prep = sort_and_dedup(loaded);
        if (!prep.was_sorted || prep.duplicates_removed > 0) {
            std::fprintf(stderr, "note: %s sorted+deduped (%zu duplicates removed)\n", file.c_str(),
                         prep.duplicates_removed);
        }
        const Keys& data = loaded;
        const std::vector<QueryKind> kinds = build_query_kinds(opt, data);

        // Build every requested index once, before any timing.
        std::vector<BuiltIndex> built;
        for (const std::string& name : split_csv(opt.indexes_csv)) {
            const IndexKind kind = kind_of(name);
            if (name != "eytzinger" && !index_available(name)) {
                std::fprintf(stderr, "note: index %s not compiled in; skipped\n", name.c_str());
                continue;
            }
            built.push_back(build_one(kind, opt, data));
            if (!opt.quiet) {
                std::fprintf(stderr, "built %-10s %8.1f ms  %zu bytes\n", name.c_str(),
                             built.back().build_ms, built.back().total_bytes);
            }
        }

        // Oracle gate for every (index, kind) before any timing counts.
        OracleReport oracle;
        bool oracle_bad = false;
        for (const BuiltIndex& b : built) {
            for (const QueryKind& qk : kinds) {
                const std::vector<std::size_t> expected = oracle_positions(data, qk.keys);
                verify_all(b, qk, expected, &oracle);
                if (oracle.mismatches > 0) {
                    oracle_bad = true;
                    break;
                }
            }
            if (oracle_bad) {
                break;
            }
        }
        if (oracle_bad) {
            std::fprintf(stderr, "oracle: MISMATCH: %s\n", oracle.first_failure.c_str());
            std::vector<Record> no_records;
            std::vector<GroupSummary> no_groups;
            write_json_receipt(opt.out, opt, gate, dataset, data.size(), git_sha, git_branch, calib,
                               built, static_cast<std::size_t>(null_batch.stats.mean), null_kway,
                               oracle, false, "oracle mismatch: " + oracle.first_failure,
                               no_records, no_groups);
            return 4;
        }

        // Warmup: one pass per (index, kind) through the batch path.
        for (std::size_t w = 0; w < opt.warmup; ++w) {
            for (const BuiltIndex& b : built) {
                for (const QueryKind& qk : kinds) {
                    (void)run_batch_shape(*b.index, qk.keys, calib.ns_per_tick);
                }
            }
        }

        std::vector<Record> records;
        std::vector<double> per_lane;
        records.reserve(built.size() * kinds.size() * opt.ks.size() * opt.shapes.size() *
                        opt.reps);

        // Repetition-major, A/B/A/B interleaved: for each rep the shape loop
        // is contiguous in time at a fixed k, so paired comparisons happen
        // inside one window.
        double null_for_rep = 0.0;
        for (std::size_t rep = 0; rep < opt.reps; ++rep) {
            // Alternate the index order every repetition so a paired
            // binary-versus-RMI delta comes from adjacent samples and a
            // first-mover advantage cannot bias it: rep 0 measures
            // binary then rmi, rep 1 measures rmi then binary, and so on.
            std::vector<const BuiltIndex*> rep_order;
            for (const BuiltIndex& b : built) {
                rep_order.push_back(&b);
            }
            if (rep % 2 == 1) {
                std::reverse(rep_order.begin(), rep_order.end());
            }
            for (const BuiltIndex* bp : rep_order) {
                const BuiltIndex& b = *bp;
                for (const QueryKind& qk : kinds) {
                    for (std::size_t k : opt.ks) {
                        for (Shape sh : opt.shapes) {
                            if (!shape_supported(b, sh)) {
                                continue;
                            }
                            null_for_rep = 0.0;
                            for (const auto& nk : null_kway) {
                                if (nk.first == k && sh != Shape::Batch) {
                                    null_for_rep = nk.second;
                                }
                            }
                            if (sh == Shape::Batch) {
                                null_for_rep = null_batch.stats.mean;
                            }
                            Record r;
                            r.dataset = dataset;
                            r.n = data.size();
                            r.index = b.name;
                            r.label = b.label;
                            r.shape = shape_name(sh);
                            r.k = k;
                            r.kind = qk.name;
                            r.rep = rep;
                            r.null_overhead_ns = null_for_rep;
                            r.run = run_one(b, sh, k, qk.keys, calib.ns_per_tick,
                                            opt.plain_timer);
                            if (!opt.quiet) {
                                std::fprintf(stderr,
                                             "%s %-10s k=%-2zu %-10s %-11s rep%zu mean %8.2f ns "
                                             "p99 %8.2f tput %.4f q/ns\n",
                                             dataset.c_str(), b.name.c_str(), k, qk.name.c_str(),
                                             shape_name(sh), rep, r.run.stats.mean,
                                             r.run.stats.p99, r.run.throughput);
                            }
                            records.push_back(std::move(r));
                        }
                    }
                }
            }
        }

        gate.load_after = read_loadavg();
        gate.freq_after = read_freqs();
        gate.governor_after = read_governor();
        gate.idle_after_ns = idle_null_floor_ns(calib);
        gate_check(gate, opt, "after");
        const bool valid = gate.ok;
        std::string reason = gate.reason;
        if (valid && gate.idle_before_ns > 0.0 &&
            gate.idle_after_ns / gate.idle_before_ns > 2.0) {
            reason = "idle floor drifted " + jnum(gate.idle_after_ns / gate.idle_before_ns) + "x";
        }

        const std::vector<GroupSummary> groups = summarize_groups(records, opt.iqr_max_rel);
        write_json_receipt(opt.out, opt, gate, dataset, data.size(), git_sha, git_branch, calib,
                           built, static_cast<std::size_t>(null_batch.stats.mean), null_kway, oracle,
                           valid, reason, records, groups);
        std::string csv_path = opt.csv;
        if (csv_path.empty()) {
            csv_path = std::filesystem::path(opt.out).replace_extension(".csv").string();
        }
        write_csv(csv_path, records);
        std::size_t noisy = 0;
        for (const GroupSummary& g : groups) {
            noisy += g.noisy ? 1 : 0;
        }
        std::fprintf(stderr,
                     "done: %s n=%zu records=%zu groups=%zu noisy=%zu valid=%s receipt=%s\n",
                     dataset.c_str(), data.size(), records.size(), groups.size(), noisy,
                     valid ? "true" : "false", opt.out.c_str());
        if (!valid) {
            return 3;
        }
    }
    gate.load_after = read_loadavg();
    gate.governor_after = read_governor();
    return 0;
}

// ---------------------------------------------------------------------------
// Hardware counters
// ---------------------------------------------------------------------------
struct PerfGroupSpec {
    const char* name;
    const char* events; // comma separated, no braces
};

const PerfGroupSpec* perf_groups(std::size_t* count) {
    static const PerfGroupSpec specs[] = {
        {"core", "cycles:u,instructions,l2_cache_misses_from_dc_misses,"
                 "ls_mab_alloc.all_allocations,ex_ret_brn_misp"},
        {"fill", "cycles:u,ls_not_halted_cyc,ls_dmnd_fills_from_sys.ext_cache_local,"
                 "ls_dispatch.ld_dispatch,ls_l1_d_tlb_miss.all"},
    };
    *count = sizeof(specs) / sizeof(specs[0]);
    return specs;
}

std::string self_path() {
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        return "epsdelta_frontier";
    }
    buf[n] = '\0';
    return std::string(buf);
}

std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    out += "'";
    return out;
}

// Parses `perf stat -x,` output into event -> raw value text.
void parse_perf_output(const std::string& text, std::vector<std::pair<std::string, std::string>>* out) {
    std::stringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        if (line.find(',') == std::string::npos) {
            continue;
        }
        std::vector<std::string> f;
        std::stringstream ls(line);
        std::string field;
        while (std::getline(ls, field, ',')) {
            f.push_back(field);
        }
        if (f.size() < 3) {
            continue;
        }
        out->emplace_back(f[2], f[0]);
    }
}

int run_perf_inner(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    if (opt.files.empty()) {
        std::fprintf(stderr, "perf-inner: no --files\n");
        return 2;
    }
    const std::string file = opt.files.front();
    const std::string dataset = std::filesystem::path(file).stem().string();
    Keys loaded = load_prefix(file, opt.n_limit).keys;
    sort_and_dedup(loaded);
    const Keys& data = loaded;
    const std::vector<QueryKind> kinds = build_query_kinds(opt, data);
    if (kinds.empty()) {
        return 2;
    }
    const QueryKind& qk = kinds.front();
    const std::vector<std::size_t> expected = oracle_positions(data, qk.keys);
    const Shape shape = opt.shapes.front();
    const std::size_t k = opt.ks.front();
    const std::string name = split_csv(opt.indexes_csv).front();
    BuiltIndex b = build_one(kind_of(name), opt, data);
    OracleReport oracle;
    verify_all(b, qk, expected, &oracle);
    if (oracle.mismatches > 0) {
        std::fprintf(stderr, "perf-inner: oracle mismatch: %s\n", oracle.first_failure.c_str());
        return 4;
    }
    // Warm once, then run the measured loop opt.perf_iters times. A run with
    // --perf-iters 0 measures nothing and exists only as the counter
    // baseline (load, build and warmup included), so the driver can subtract
    // it and report counters for the measured loop alone.
    (void)run_batch_shape(*b.index, qk.keys, calib.ns_per_tick);
    RunResult r;
    if (opt.perf_iters > 0) {
        for (std::size_t it = 0; it < opt.perf_iters; ++it) {
            const RunResult one = run_one(b, shape, k, qk.keys, calib.ns_per_tick);
            r.stats.mean += one.stats.mean;
            r.stats.p50 += one.stats.p50;
            r.stats.p95 += one.stats.p95;
            r.stats.p99 += one.stats.p99;
            r.stats.min = r.stats.min == 0.0 ? one.stats.min
                                             : std::min(r.stats.min, one.stats.min);
            r.stats.max = std::max(r.stats.max, one.stats.max);
            r.stats.count = one.stats.count;
            r.wall_ns += one.wall_ns;
            r.throughput += one.throughput;
            r.fallbacks += one.fallbacks;
            r.probes += one.probes;
        }
        const double inv = 1.0 / static_cast<double>(opt.perf_iters);
        r.stats.mean *= inv;
        r.stats.p50 *= inv;
        r.stats.p95 *= inv;
        r.stats.p99 *= inv;
        r.throughput *= inv;
        r.probes /= opt.perf_iters;
    }
    const LoadAvg la = read_loadavg();
    if (!opt.perf_json_out.empty()) {
        ensure_parent_dir(opt.perf_json_out);
        std::ofstream out(opt.perf_json_out);
        out << "{\"dataset\": " << jstr(dataset) << ", \"n\": " << data.size()
            << ", \"index\": " << jstr(b.name) << ", \"label\": " << jstr(b.label)
            << ", \"k\": " << k << ", \"kind\": " << jstr(qk.name)
            << ", \"shape\": " << jstr(shape_name(shape)) << ", \"count\": " << r.stats.count
            << ", \"mean_ns\": " << jnum(r.stats.mean) << ", \"p50_ns\": " << jnum(r.stats.p50)
            << ", \"p95_ns\": " << jnum(r.stats.p95) << ", \"p99_ns\": " << jnum(r.stats.p99)
            << ", \"wall_ns\": " << jnum(r.wall_ns)
            << ", \"throughput_q_per_ns\": " << jnum(r.throughput)
            << ", \"fallbacks\": " << r.fallbacks << ", \"probes\": " << r.probes
            << ", \"iters\": " << opt.perf_iters
            << ", \"tsc_ghz\": " << jnum(calib.tsc_ghz)
            << ", \"loadavg_1m\": " << jnum(la.one)
            << ", \"build_ms\": " << jnum(b.build_ms) << "}\n";
    }
    return 0;
}

int run_perf(const Options& opt) {
    const std::string self = self_path();
    std::size_t n_groups = 0;
    const PerfGroupSpec* groups = perf_groups(&n_groups);

    struct PerfRun {
        std::vector<std::pair<std::string, std::string>> counters;
        std::string inner_json;
        std::string raw;
        bool ok = false;
    };

    // One `perf stat` invocation around the inner harness with a given number
    // of measured-loop iterations (0 = counter baseline: load + build + warmup).
    auto run_once = [&](const std::string& file, const std::string& idx, std::size_t k, Shape sh,
                        const std::string& kind, std::size_t gi, std::size_t iters) -> PerfRun {
        PerfRun pr;
        const std::string tmp = std::filesystem::temp_directory_path().string() +
                                "/epsdelta_perf_inner_" + std::to_string(getpid()) + ".json";
        const std::string pout = std::filesystem::temp_directory_path().string() +
                                 "/epsdelta_perf_stat_" + std::to_string(getpid()) + ".csv";
        const std::string errfile = std::filesystem::temp_directory_path().string() +
                                    "/epsdelta_perf_stderr.log";
        std::string inner = self + " --perf-inner --quiet --files " + shell_quote(file) + " --n " +
                            std::to_string(opt.n_limit) + " --indexes " + shell_quote(idx) +
                            " --k " + std::to_string(k) + " --queries " +
                            std::to_string(opt.perf_queries) + " --reps 1 --warmup 1 --shapes " +
                            shell_quote(shape_name(sh)) + " --kinds " + shell_quote(kind) +
                            " --seed " + std::to_string(opt.seed) + " --pgm-eps " +
                            std::to_string(opt.pgm_eps) + " --rmi-buckets " +
                            std::to_string(opt.rmi_buckets) + " --perf-iters " +
                            std::to_string(iters) + " --perf-json-out " + shell_quote(tmp);
        if (opt.pin_core >= 0) {
            inner = "taskset -c " + std::to_string(opt.pin_core) + " " + inner;
        }
        const std::string cmd = "perf stat -x, -o " + shell_quote(pout) + " -e " +
                                shell_quote(std::string("{") + groups[gi].events + "}") + " -- " +
                                inner + " 2>>" + errfile;
        std::string console;
        const int rc = run_command(cmd, &console);
        {
            std::ifstream ps(pout);
            if (ps) {
                std::stringstream ss;
                ss << ps.rdbuf();
                pr.raw = ss.str();
            } else {
                pr.raw = console;
            }
        }
        parse_perf_output(pr.raw, &pr.counters);
        std::ifstream jin(tmp);
        if (jin) {
            std::stringstream js;
            js << jin.rdbuf();
            pr.inner_json = js.str();
        }
        pr.ok = (rc == 0) && !pr.inner_json.empty();
        std::remove(tmp.c_str());
        std::remove(pout.c_str());
        return pr;
    };

    auto counter_value = [](const PerfRun& r, const std::string& ev) -> double {
        for (const auto& c : r.counters) {
            if (c.first == ev) {
                try {
                    return std::stod(c.second);
                } catch (...) {
                    return -1.0;
                }
            }
        }
        return -1.0;
    };

    ensure_parent_dir(opt.out);
    std::ofstream out(opt.out);
    out << "{\n  \"schema\": \"epsdelta.frontier.perf/1\",\n";
    out << "  \"tag\": " << jstr(opt.tag) << ",\n";
    out << "  \"metadata\": {\"timestamp\": " << jstr(iso_now())
        << ", \"hostname\": " << jstr(read_hostname())
        << ", \"loadavg\": " << jstr(read_loadavg().raw)
        << ", \"perf_event_paranoid\": "
        << jstr(read_text_file("/proc/sys/kernel/perf_event_paranoid")) << ", \"perf_version\": ";
    {
        std::string v;
        (void)run_command("perf --version 2>&1 | head -1", &v);
        out << jstr(v);
    }
    out << ", \"queries\": " << opt.perf_queries << ", \"iters\": " << opt.perf_iters
        << ", \"perf_reps\": " << opt.perf_reps
        << ", \"n\": " << opt.n_limit << ", \"seed\": " << opt.seed
        << ", \"pinned_cpu\": " << opt.pin_core << ", \"governor\": " << jstr(read_governor())
        << ", \"epp\": " << jstr(read_epp()) << "},\n";
    out << "  \"notes\": \"counters_per_iter = (measure_run - baseline_run) / iters; the "
           "baseline run performs load, build and warmup with no measured loop\",\n";
    out << "  \"records\": [\n";
    std::size_t count = 0;
    std::size_t failures = 0;
    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        for (const std::string& idx : split_csv(opt.perf_indexes_csv)) {
            if (idx != "eytzinger" && !index_available(idx)) {
                continue;
            }
            for (std::size_t k : opt.perf_ks) {
                for (Shape sh : opt.perf_shapes) {
                    if (sh != Shape::Batch && idx == "tlx") {
                        continue; // TLX exposes no inspectable search state
                    }
                    for (const std::string& kind : opt.perf_kinds) {
                        for (std::size_t gi = 0; gi < n_groups; ++gi) {
                            // First baseline is thrown away: it pays the
                            // cold start (page cache, first-touch) that would
                            // otherwise leak into the subtraction.
                            (void)run_once(file, idx, k, sh, kind, gi, 0);
                            std::vector<PerfRun> bases;
                            std::vector<PerfRun> meas_runs;
                            for (std::size_t pr = 0; pr < opt.perf_reps; ++pr) {
                                bases.push_back(run_once(file, idx, k, sh, kind, gi, 0));
                                meas_runs.push_back(
                                    run_once(file, idx, k, sh, kind, gi, opt.perf_iters));
                            }
                            const PerfRun& base = bases.front();
                            const PerfRun& meas = meas_runs.front();
                            for (const PerfRun& pr : bases) {
                                failures += pr.ok ? 0 : 1;
                            }
                            for (const PerfRun& pr : meas_runs) {
                                failures += pr.ok ? 0 : 1;
                            }
                            if (count > 0) {
                                out << ",\n";
                            }
                            ++count;
                            out << "    {\"dataset\": " << jstr(dataset) << ", \"index\": "
                                << jstr(idx) << ", \"k\": " << k << ", \"kind\": " << jstr(kind)
                                << ", \"shape\": " << jstr(shape_name(sh))
                                << ", \"group\": " << jstr(groups[gi].name)
                                << ", \"ok\": " << jbool(base.ok && meas.ok)
                                << ", \"baseline_counters\": {";
                            for (std::size_t c = 0; c < base.counters.size(); ++c) {
                                out << (c ? ", " : "") << jstr(base.counters[c].first) << ": "
                                    << jstr(base.counters[c].second);
                            }
                            out << "}, \"measure_counters\": {";
                            for (std::size_t c = 0; c < meas.counters.size(); ++c) {
                                out << (c ? ", " : "") << jstr(meas.counters[c].first) << ": "
                                    << jstr(meas.counters[c].second);
                            }
                            out << "}, \"counters_per_iter\": {";
                            for (std::size_t c = 0; c < meas.counters.size(); ++c) {
                                std::vector<double> deltas;
                                for (std::size_t pr = 0; pr < opt.perf_reps; ++pr) {
                                    const double b =
                                        counter_value(bases[pr], meas.counters[c].first);
                                    const double m =
                                        counter_value(meas_runs[pr], meas.counters[c].first);
                                    if (b >= 0.0 && m >= 0.0 && opt.perf_iters > 0) {
                                        deltas.push_back((m - b) /
                                                         static_cast<double>(opt.perf_iters));
                                    }
                                }
                                const double per =
                                    deltas.empty() ? -1.0 : spread(deltas).median;
                                out << (c ? ", " : "") << jstr(meas.counters[c].first) << ": "
                                    << (per < 0.0 ? std::string("\"unavailable\"") : jnum(per));
                            }
                            out << "}, \"inner\": "
                                << (meas.inner_json.empty() ? std::string("null")
                                                            : meas.inner_json);
                            out << "}";
                            if (!opt.quiet) {
                                std::fprintf(stderr, "perf %s %s k=%zu %s %s %s\n",
                                             dataset.c_str(), idx.c_str(), k, shape_name(sh),
                                             groups[gi].name, (base.ok && meas.ok) ? "ok" : "FAIL");
                            }
                        }
                    }
                }
            }
        }
    }
    out << "\n  ]\n}\n";
    std::fprintf(stderr, "perf: %zu records, %zu failures -> %s\n", count, failures,
                 opt.out.c_str());
    return failures == 0 ? 0 : 5;
}

// ---------------------------------------------------------------------------
// Counter availability probe
// ---------------------------------------------------------------------------
int run_perf_probe(const Options& opt) {
    const char* candidates[] = {
        "cycles", "cycles:u", "instructions", "cache-misses", "cache-references",
        "branch-misses", "stalled-cycles-frontend", "stalled-cycles-backend", "LLC-loads",
        "LLC-load-misses", "mem_load_retired.l3_miss", "ls_not_halted_cyc",
        "ls_dispatch.ld_dispatch", "ls_mab_alloc.all_allocations", "ls_alloc_mab_count",
        "ls_inef_sw_pref.mab_mch_cnt", "l2_cache_misses_from_dc_misses",
        "l2_cache_req_stat.ls_rd_blk_c", "ls_dmnd_fills_from_sys.ext_cache_local",
        "ls_dmnd_fills_from_sys.mem_io_local", "ls_any_fills_from_sys.int_cache",
        "ls_l1_d_tlb_miss.all", "l2_latency.l2_cycles_waiting_on_fills", "ex_ret_brn_misp",
        "ex_ret_instr", "de_no_dispatch_per_system_control", "ic_fw32",
    };
    struct EvResult {
        std::string event;
        std::string value;
        std::string raw;
        std::string status;
    };
    std::vector<EvResult> results;
    for (const char* ev : candidates) {
        std::string out;
        const std::string cmd = std::string("perf stat -x, -e ") + shell_quote(ev) +
                                " -- sleep 0.05 2>&1";
        const int rc = run_command(cmd, &out);
        EvResult r;
        r.event = ev;
        r.raw = out;
        std::vector<std::pair<std::string, std::string>> parsed;
        parse_perf_output(out, &parsed);
        for (const auto& p : parsed) {
            if (p.first == ev) {
                r.value = p.second;
            }
        }
        if ((rc != 0) || r.raw.find("Bad event name") != std::string::npos ||
            r.raw.find("syntax error") != std::string::npos) {
            r.status = "unsupported";
        } else if (r.value.empty() || r.value == "<not supported>") {
            r.status = "not_supported";
        } else if (r.value == "<not counted>") {
            r.status = "not_counted";
        } else {
            r.status = "ok";
        }
        results.push_back(std::move(r));
    }

    std::size_t n_groups = 0;
    const PerfGroupSpec* groups = perf_groups(&n_groups);
    std::vector<EvResult> group_results;
    for (std::size_t gi = 0; gi < n_groups; ++gi) {
        std::string out;
        const std::string cmd = std::string("perf stat -x, -e ") +
                                shell_quote(std::string("{") + groups[gi].events + "}") +
                                " -- sleep 0.05 2>&1";
        const int rc = run_command(cmd, &out);
        EvResult r;
        r.event = groups[gi].name;
        r.raw = out;
        r.status = (rc == 0 && out.find("<not counted>") == std::string::npos &&
                    out.find("not supported") == std::string::npos)
                       ? "ok"
                       : "failed";
        group_results.push_back(std::move(r));
    }
    // Ceiling probe: six events in one group.
    {
        std::string out;
        const std::string cmd =
            "perf stat -x, -e '{cycles:u,instructions,branch-misses,ls_dispatch.ld_dispatch,"
            "ex_ret_brn_misp,ls_mab_alloc.all_allocations}' -- sleep 0.05 2>&1";
        (void)run_command(cmd, &out);
        EvResult r;
        r.event = "group_of_six";
        r.raw = out;
        r.status = out.find("<not counted>") == std::string::npos ? "ok" : "all_not_counted";
        group_results.push_back(std::move(r));
    }

    ensure_parent_dir(opt.out);
    std::ofstream out(opt.out);
    out << "{\n  \"schema\": \"epsdelta.frontier.perf_probe/1\",\n";
    out << "  \"timestamp\": " << jstr(iso_now()) << ",\n";
    out << "  \"hostname\": " << jstr(read_hostname()) << ",\n";
    out << "  \"perf_event_paranoid\": "
        << jstr(read_text_file("/proc/sys/kernel/perf_event_paranoid")) << ",\n";
    out << "  \"perf_version\": ";
    {
        std::string v;
        (void)run_command("perf --version 2>&1 | head -1", &v);
        out << jstr(v);
    }
    out << ",\n  \"cpuinfo_model\": ";
    {
        std::string v;
        (void)run_command("grep -m1 'model name' /proc/cpuinfo | cut -d: -f2-", &v);
        out << jstr(v);
    }
    out << ",\n  \"sysctl_to_enable_more\": "
           "\"sudo sysctl -w kernel.perf_event_paranoid=0\"\n";
    out << "  ,\"events\": [\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        out << "    {\"event\": " << jstr(results[i].event) << ", \"status\": "
            << jstr(results[i].status) << ", \"value\": " << jstr(results[i].value)
            << ", \"raw\": " << jstr(results[i].raw) << "}";
        out << (i + 1 < results.size() ? ",\n" : "\n");
    }
    out << "  ],\n  \"groups\": [\n";
    for (std::size_t i = 0; i < group_results.size(); ++i) {
        out << "    {\"group\": " << jstr(group_results[i].event) << ", \"status\": "
            << jstr(group_results[i].status) << ", \"raw\": " << jstr(group_results[i].raw) << "}";
        out << (i + 1 < group_results.size() ? ",\n" : "\n");
    }
    out << "  ]\n}\n";
    std::fprintf(stderr, "perf-probe: wrote %s\n", opt.out.c_str());
    return 0;
}

// ---------------------------------------------------------------------------
// Userspace memory proxies
// ---------------------------------------------------------------------------
int run_memory_probe(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    const std::size_t sizes[] = {1 << 10,  4 << 10,   16 << 10,  64 << 10,  256 << 10,
                                 1 << 20,  4 << 20,   8 << 20,   16 << 20,  32 << 20,
                                 64 << 20, 128 << 20, 256 << 20, 512 << 20};
    std::vector<PointerChasePoint> chase;
    for (std::size_t s : sizes) {
        chase.push_back(pointer_chase(s, calib));
    }
    const std::size_t stream_sizes[] = {1 << 20, 16 << 20, 128 << 20};
    std::vector<StreamPoint> stream;
    for (std::size_t s : stream_sizes) {
        stream.push_back(stream_read(s, calib));
    }
    const LoadAvg la = read_loadavg();
    ensure_parent_dir(opt.out);
    std::ofstream out(opt.out);
    out << "{\n  \"schema\": \"epsdelta.frontier.memory_probe/1\",\n";
    out << "  \"timestamp\": " << jstr(iso_now()) << ",\n";
    out << "  \"hostname\": " << jstr(read_hostname()) << ",\n";
    out << "  \"tsc_ghz\": " << jnum(calib.tsc_ghz) << ",\n";
    out << "  \"loadavg\": " << jstr(la.raw) << ",\n";
    out << "  \"pinned_cpu\": " << opt.pin_core << ",\n";
    out << "  \"pointer_chase\": [";
    for (std::size_t i = 0; i < chase.size(); ++i) {
        out << (i ? ", " : "") << "{\"working_set_bytes\": " << chase[i].bytes
            << ", \"ns_per_dependent_access\": " << jnum(chase[i].ns_per_access)
            << ", \"accesses\": " << chase[i].accesses << "}";
    }
    out << "],\n  \"stream_read\": [";
    for (std::size_t i = 0; i < stream.size(); ++i) {
        out << (i ? ", " : "") << "{\"working_set_bytes\": " << stream[i].bytes
            << ", \"ns_per_byte\": " << jnum(stream[i].ns_per_byte) << "}";
    }
    out << "]\n}\n";
    std::fprintf(stderr, "memory-probe: wrote %s\n", opt.out.c_str());
    return 0;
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
        if (opt.perf_probe) {
            return run_perf_probe(opt);
        }
        if (opt.probe_memory) {
            return run_memory_probe(opt);
        }
        if (opt.perf_inner) {
            return run_perf_inner(opt);
        }
        if (opt.perf) {
            return run_perf(opt);
        }
        return run_sweep(opt);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
}
