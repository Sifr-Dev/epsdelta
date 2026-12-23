// Track B: execution-layer co-design kernels for learned lower_bound.
//
// Companion target to epsdelta_frontier (the inherited MLP harness). It
// measures the same five exact indexes but adds the co-designed kernels of
// docs/frontier_track_b.md:
//
//   B1  branchless AVX2 last mile over the bounded +/- epsilon window
//       (include/frontier/kernels/simd_window.hpp)
//   B2  group-prefetch learned lookup: stage 1 for k lanes, prefetch every
//       64-byte line of every lane's window (deduplicated), then the B1 last
//       mile for all k lanes (include/frontier/kernels/group_lookup.hpp)
//   B3  cache-line-aware epsilon: the expected-LLC-transaction model and the
//       measured eps / bucket sweep (include/frontier/kernels/epsilon_lines.hpp)
//
// Hard rules, inherited from CREW.md and enforced here:
//   * every produced answer is compared against std::lower_bound before its
//     timing record is written; one mismatch marks the receipt invalid and
//     exits 4. Timing runs are therefore oracle-gated inline, not only by a
//     separate gate pass;
//   * a quiet-host gate (external 1-min loadavg <= --max-load, no foreign
//     process above --max-competitor-pct) refuses to time otherwise;
//   * repetitions are the outer loop and every kernel/k is re-measured inside
//     each repetition, so paired A/B comparisons happen inside one window;
//   * receipts record git SHA, branch, ISO time, loadavg before/after,
//     governor, EPP, scaling_cur_freq, TSC GHz, nproc, dataset, n, seed,
//     oracle counts and repetitions.
//
// Usage:
//   scripts/frontier_run.sh ./build/epsdelta_frontier_kernels
//     --files <bin...> --n 50000000 --kernels binary.pf,pgm.group
//     --k 1,2,4,8,16,32 --kinds existing,missing --queries 20000 --reps 5
//     --pin-core 2 --out artifacts/proofs/frontier/trackB/<tag>.json
//
// Modes: --sweep (default), --verify-only, --space, --b3-sweep, --perf,
// --perf-inner, --list-kernels.

#include "binary_search_index.hpp"
#include "dataset.hpp"
#include "frontier/eytzinger.hpp"
#include "frontier/host_probe.hpp"
#include "frontier/kernels/epsilon_lines.hpp"
#include "frontier/kernels/group_lookup.hpp"
#include "frontier/kernels/simd_window.hpp"
#include "frontier/kernels/window_sources.hpp"
#include "frontier/stats.hpp"
#include "frontier/stepper.hpp"
#include "index_factory.hpp"
#include "pgm_index_wrapper.hpp"
#include "two_stage_rmi.hpp"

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
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <sched.h>
#include <unistd.h>

namespace {

using namespace epsdelta;
using namespace epsdelta::frontier;
using namespace epsdelta::frontier::kernels;

volatile std::size_t g_sink = 0;
inline void sink(std::size_t v) { g_sink = g_sink + (v & 0xffff); }

std::string iso_now() {
    const std::time_t t = std::time(nullptr);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return std::string(buf);
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    o += buf;
                } else {
                    o += c;
                }
        }
    }
    return o;
}
std::string jstr(const std::string& s) { return "\"" + json_escape(s) + "\""; }
std::string jnum(double v) {
    if (!std::isfinite(v)) {
        return "null";
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return std::string(buf);
}

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------
struct Options {
    std::vector<std::string> files;
    std::size_t n_limit = 0;
    std::string kernels_csv =
        "binary.plain,binary.serial,binary.pf,eytz.plain,eytz.serial,eytz.pf,"
        "pgm.plain,pgm.bin.serial,pgm.bin.pf,pgm.simd,pgm.group,pgm.group.np,pgm.pipe,"
        "rmi.plain,rmi.bin.serial,rmi.bin.pf,rmi.simd,rmi.group,"
        "rmiroot.bin.serial,rmiroot.bin.pf,rmiroot.simd,rmiroot.group";
    std::vector<std::size_t> ks{1, 2, 4, 8, 16, 32};
    std::size_t queries = 20000;
    std::size_t reps = 5;
    std::size_t warmup = 1;
    std::size_t verify_queries = 100000;
    std::uint64_t seed = 42;
    std::string out = "artifacts/proofs/frontier/trackB/sweep.json";
    std::string csv;
    std::string tag;
    std::vector<std::string> kinds{"existing", "missing"};
    double max_load = 2.0;
    double max_competitor_pct = 15.0;
    double iqr_max_rel = 0.25;
    int pin_core = -1;
    std::size_t pgm_eps = 64;
    std::size_t rmi_buckets = 16384;
    std::size_t rmi_root_segments = 256;
    bool loud = false;
    bool space = false;
    bool b3_sweep = false;
    bool verify_only = false;
    bool perf = false;
    bool perf_inner = false;
    bool model_probe = false;
    bool list_kernels = false;
    std::string perf_json_out;
    std::size_t perf_iters = 5;
    std::size_t perf_reps = 1;
};

void usage() {
    std::printf(
        "Usage: epsdelta_frontier_kernels --files <binary-u64...> [options]\n"
        "  --n N                    use first N keys (0 = all)\n"
        "  --kernels a,b,c          kernel ids (see --list-kernels)\n"
        "  --k a,b,c                lane counts (default 1,2,4,8,16,32)\n"
        "  --kinds a,b              existing|missing (default both)\n"
        "  --queries Q              timed queries per kind (default 20000)\n"
        "  --verify-queries V       queries for --verify-only (default 100000)\n"
        "  --reps R                 repetition cycles, interleaved (default 5)\n"
        "  --warmup W               warmup passes per config (default 1)\n"
        "  --seed S                 query seed (default 42)\n"
        "  --pgm-eps E              PGM epsilon (default 64)\n"
        "  --rmi-buckets B          RMI bucket count (default 16384)\n"
        "  --rmi-root-segments M    root model segments over the buckets (default 256)\n"
        "  --out FILE.json          receipt\n"
        "  --csv FILE.csv           flat per-rep CSV\n"
        "  --tag NAME               receipt tag\n"
        "  --pin-core C             pin before timing\n"
        "  --max-load X             quiet-host gate (default 2.0)\n"
        "  --max-competitor-pct X   competitor gate (default 15)\n"
        "  --iqr-max-rel X          noisy-group threshold (default 0.25)\n"
        "  --space                  space table mode\n"
        "  --b3-sweep               epsilon / bucket sweep with the line model\n"
        "  --verify-only            oracle gate over the whole config set, no timing\n"
        "  --perf / --perf-inner    hardware-counter mode\n"
        "  --model-probe            time stage 1 only (model-stage attribution)\n"
        "  --list-kernels           print kernel ids and exit\n");
}

// ---------------------------------------------------------------------------
// Kernel ids
// ---------------------------------------------------------------------------
struct KernelInfo {
    const char* id;
    const char* family;  // binary | eytzinger | pgm | rmi | rmiroot
    const char* engine;  // plain | kway | phased
    const char* last_mile;
    bool needs_prefetch; // kway prefetching / phased prefetching
};

const KernelInfo kKernels[] = {
    {"binary.plain", "binary", "plain", "std::lower_bound", false},
    {"binary.serial", "binary", "kway", "binary", false},
    {"binary.pf", "binary", "kway", "binary", true},
    {"eytz.plain", "eytzinger", "plain", "eytzinger descent", false},
    {"eytz.serial", "eytzinger", "kway", "eytzinger descent", false},
    {"eytz.pf", "eytzinger", "kway", "eytzinger descent", true},
    {"pgm.plain", "pgm", "plain", "wrapper lower_bound", false},
    {"pgm.bin.serial", "pgm", "kway", "window binary search", false},
    {"pgm.bin.pf", "pgm", "kway", "window binary search", true},
    {"pgm.simd", "pgm", "plain", "avx2 rank", false},
    {"pgm.simd.full", "pgm", "plain", "avx2 full-window rank", false},
    {"pgm.group", "pgm", "phased", "avx2 rank", true},
    {"pgm.group.np", "pgm", "phased", "avx2 rank", false},
    {"pgm.pipe", "pgm", "pipelined", "avx2 rank", true},
    {"pgm.pipe.np", "pgm", "pipelined", "avx2 rank", false},
    {"rmi.plain", "rmi", "plain", "wrapper lower_bound", false},
    {"rmi.bin.serial", "rmi", "kway", "window binary search", false},
    {"rmi.bin.pf", "rmi", "kway", "window binary search", true},
    {"rmi.simd", "rmi", "plain", "avx2 rank", false},
    {"rmi.group", "rmi", "phased", "avx2 rank", true},
    {"rmi.group.np", "rmi", "phased", "avx2 rank", false},
    {"rmiroot.bin.serial", "rmiroot", "kway", "window binary search", false},
    {"rmiroot.bin.pf", "rmiroot", "kway", "window binary search", true},
    {"rmiroot.simd", "rmiroot", "plain", "avx2 rank", false},
    {"rmiroot.group", "rmiroot", "phased", "avx2 rank", true},
    {"rmiroot.group.np", "rmiroot", "phased", "avx2 rank", false},
    {"rmiroot.pipe", "rmiroot", "pipelined", "avx2 rank", true},
};
constexpr std::size_t kKernelCount = sizeof(kKernels) / sizeof(kKernels[0]);

const KernelInfo* kernel_info(const std::string& id) {
    for (std::size_t i = 0; i < kKernelCount; ++i) {
        if (id == kKernels[i].id) {
            return &kKernels[i];
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Parsing helpers
// ---------------------------------------------------------------------------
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

// ---------------------------------------------------------------------------
// Quiet-host gate (same rules as the inherited harness)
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
    CompetitorSnapshot s;
    const std::string cmd =
        "ps -eo pcpu=,pid=,args= --sort=-pcpu --no-headers 2>/dev/null | head -12";
    std::string out;
    (void)run_command(cmd, &out);
    const pid_t self = getpid();
    const pid_t parent = getppid();
    std::stringstream ss(out);
    std::string line;
    while (std::getline(ss, line)) {
        std::stringstream ls(line);
        double pcpu = 0.0;
        long pid = 0;
        ls >> pcpu >> pid;
        std::string args;
        std::getline(ls, args);
        while (!args.empty() && args.front() == ' ') {
            args.erase(args.begin());
        }
        if (pid == self || pid == parent) {
            continue;
        }
        // The probe is `ps -eo pcpu=,...` itself, which reports its own
        // lifetime-average CPU as 100 percent on a loaded moment. It is not a
        // competitor, and counting it would refuse every window that happens
        // to catch ps while it runs.
        if (args.find("ps -eo pcpu") != std::string::npos ||
            args.find("--sort=-pcpu") != std::string::npos) {
            continue;
        }
        s.top.push_back(Competitor{pcpu, args});
        if (pcpu > s.max_pcpu) {
            s.max_pcpu = pcpu;
            s.max_args = args;
        }
    }
    return s;
}

struct Gate {
    LoadAvg load_before;
    LoadAvg load_after;
    CompetitorSnapshot competitors_before;
    std::string governor_before;
    std::string governor_after;
    std::string epp_before;
    std::string epp_after;
    FreqInfo freq_before;
    FreqInfo freq_after;
    double idle_before_ns = 0.0;
    double idle_after_ns = 0.0;
    bool ok = true;
    std::string reason;
};

void gate_check(Gate& g, const Options& opt, const char* stage) {
    const LoadAvg la = (std::strcmp(stage, "before") == 0) ? g.load_before : g.load_after;
    const double eff = la.one - 1.0; // this process runs one busy thread
    if (eff > opt.max_load) {
        g.ok = false;
        g.reason = std::string("external loadavg_1m ") + jnum(eff) + " (raw " + jnum(la.one) +
                   ") > " + jnum(opt.max_load) + " at " + stage;
    }
    if (std::strcmp(stage, "before") == 0 &&
        g.competitors_before.max_pcpu > opt.max_competitor_pct) {
        g.ok = false;
        g.reason = "competitor " + jnum(g.competitors_before.max_pcpu) + "% > " +
                   jnum(opt.max_competitor_pct) + "%: " + g.competitors_before.max_args;
    }
}

void pin_to_core(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        std::fprintf(stderr, "note: sched_setaffinity(cpu%d) failed\n", cpu);
    }
}

std::string self_path() {
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        return "epsdelta_frontier_kernels";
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

void ensure_parent_dir(const std::string& path) {
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
}

// ---------------------------------------------------------------------------
// Dataset loading
// ---------------------------------------------------------------------------
// Reads only the first n keys of a SOSD/raw uint64 file (the canonical
// datasets are sorted, so the prefix is exactly what the full loader would
// take). Mirrors the inherited harness so the two targets agree on n.
Keys load_prefix(const std::string& path, std::size_t n_limit) {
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
    std::uint64_t count = 0;
    if (!ec && bytes % sizeof(std::uint64_t) == 0 && bytes / sizeof(std::uint64_t) >= 2 &&
        header == bytes / sizeof(std::uint64_t) - 1) {
        count = header;
    } else {
        count = static_cast<std::uint64_t>(bytes / sizeof(std::uint64_t));
        in.seekg(0, std::ios::beg);
    }
    // n_limit 0 means "the whole file" (matching the inherited harness and the
    // --n documentation); any other value bounds the prefix.
    const std::size_t want =
        n_limit == 0 ? static_cast<std::size_t>(count)
                     : static_cast<std::size_t>(std::min<std::uint64_t>(count, n_limit));
    Keys out(want);
    if (want > 0) {
        in.read(reinterpret_cast<char*>(out.data()),
                static_cast<std::streamsize>(want * sizeof(std::uint64_t)));
        if (static_cast<std::size_t>(in.gcount()) != want * sizeof(std::uint64_t)) {
            throw std::runtime_error("short read on dataset prefix: " + path);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Built context
// ---------------------------------------------------------------------------
struct Context {
    Keys data; // sorted, deduped owner of the key array
    std::unique_ptr<EytzingerIndex> eytz;
    std::unique_ptr<PGMIndexWrapper> pgm;
    std::unique_ptr<TwoStageRMI> rmi;
    RmiRootModel root;
    double eytz_build_ms = 0.0;
    double pgm_build_ms = 0.0;
    double rmi_build_ms = 0.0;
    double root_build_ms = 0.0;
    bool have_eytz = false;
    bool have_pgm = false;
    bool have_rmi = false;
    bool have_root = false;

    const std::uint64_t* keys() const { return data.data(); }
    std::size_t n() const { return data.size(); }
};

bool family_needed(const Options& opt, const char* family) {
    for (const std::string& id : split_csv(opt.kernels_csv)) {
        const KernelInfo* ki = kernel_info(id);
        if (ki == nullptr) {
            throw std::runtime_error("unknown kernel id: " + id);
        }
        if (std::strcmp(ki->family, family) == 0) {
            return true;
        }
    }
    return false;
}

Context build_context(const Options& opt, Keys data) {
    Context ctx;
    ctx.data = std::move(data);
    if (family_needed(opt, "eytzinger")) {
        auto t0 = std::chrono::steady_clock::now();
        ctx.eytz = std::make_unique<EytzingerIndex>();
        ctx.eytz->build(ctx.data);
        ctx.eytz_build_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ctx.have_eytz = true;
    }
    if (family_needed(opt, "pgm")) {
        auto t0 = std::chrono::steady_clock::now();
        ctx.pgm = std::make_unique<PGMIndexWrapper>(opt.pgm_eps);
        ctx.pgm->build(ctx.data);
        ctx.pgm_build_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ctx.have_pgm = true;
    }
    if (family_needed(opt, "rmi") || family_needed(opt, "rmiroot")) {
        auto t0 = std::chrono::steady_clock::now();
        ctx.rmi = std::make_unique<TwoStageRMI>(
            TwoStageRMI::Params{opt.rmi_buckets, LastMileMode::Binary});
        ctx.rmi->build(ctx.data);
        ctx.rmi_build_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ctx.have_rmi = true;
        if (family_needed(opt, "rmiroot")) {
            auto t1 = std::chrono::steady_clock::now();
            ctx.root.build(ctx.rmi->buckets(), opt.rmi_root_segments);
            ctx.root_build_ms = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - t1)
                                    .count();
            ctx.have_root = true;
        }
    }
    return ctx;
}

// ---------------------------------------------------------------------------
// Run results
// ---------------------------------------------------------------------------
struct RunResult {
    LatStats stats;
    double wall_ns = 0.0;
    double throughput = 0.0;
    KernelCounters counters;
    std::size_t probes = 0;
    std::size_t checked = 0;
    std::size_t mismatches = 0;
    std::string first_failure;
    double model_ns_per_q = 0.0;
    double prefetch_ns_per_q = 0.0;
    double lastmile_ns_per_q = 0.0;
};

void finalize(RunResult& r, std::vector<double>& lat, double wall_ns, std::size_t nq,
              double ns_per_tick) {
    r.wall_ns = wall_ns;
    r.stats = summarize(lat);
    r.throughput = wall_ns > 0.0 ? static_cast<double>(nq) / wall_ns : 0.0;
    if (nq > 0) {
        r.model_ns_per_q = r.counters.model_ns / static_cast<double>(nq);
        r.prefetch_ns_per_q = r.counters.prefetch_ns / static_cast<double>(nq);
        r.lastmile_ns_per_q = r.counters.lastmile_ns / static_cast<double>(nq);
    }
    (void)ns_per_tick;
}

// Compares a produced answer array against the oracle and records the first
// failure. Timing is only ever reported when this returns 0.
std::size_t check_answers(const std::vector<std::size_t>& out, const std::vector<std::size_t>& want,
                          const Keys& q, std::string* first) {
    std::size_t bad = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i] != want[i]) {
            if (bad == 0 && first != nullptr) {
                std::ostringstream os;
                os << "i=" << i << " key=" << q[i] << " got=" << out[i] << " want=" << want[i];
                *first = os.str();
            }
            ++bad;
        }
    }
    return bad;
}

// One query at a time (batch protocol).
template <class Fn>
RunResult run_plain_engine(const Keys& q, const std::vector<std::size_t>& want, double ns_per_tick,
                           Fn&& fn) {
    RunResult r;
    std::vector<double> lat;
    lat.reserve(q.size());
    std::vector<std::size_t> out(q.size());
    const auto w0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < q.size(); ++i) {
        const std::uint64_t t0 = read_timer();
        out[i] = fn(q[i]);
        const std::uint64_t t1 = read_timer();
        lat.push_back(static_cast<double>(t1 - t0) * ns_per_tick);
    }
    const auto w1 = std::chrono::steady_clock::now();
    sink(out.empty() ? 0 : out.back());
    r.mismatches = check_answers(out, want, q, &r.first_failure);
    r.checked = q.size();
    finalize(r, lat, std::chrono::duration<double, std::nano>(w1 - w0).count(), q.size(),
             ns_per_tick);
    return r;
}

// k-lane round-robin engine (inherited serialized / pipelined shape).
template <class Stepper>
RunResult run_kway_engine(const Stepper& st, bool pipelined, std::size_t k, const Keys& q,
                          const std::vector<std::size_t>& want, double ns_per_tick) {
    RunResult r;
    LaneTimer timer(q.size(), ns_per_tick, k == 1);
    std::vector<std::size_t> out(q.size(), 0);
    const auto w0 = std::chrono::steady_clock::now();
    run_kway(st, pipelined, k, q.data(), q.size(), out.data(), &r.counters, &timer, &r.probes);
    const auto w1 = std::chrono::steady_clock::now();
    sink(out.empty() ? 0 : out.back());
    r.mismatches = check_answers(out, want, q, &r.first_failure);
    r.checked = q.size();
    finalize(r, timer.samples(), std::chrono::duration<double, std::nano>(w1 - w0).count(), q.size(),
             ns_per_tick);
    return r;
}

// Group-prefetch engine.
template <class Source, RankKernel R, bool kPrefetch>
RunResult run_phased_engine(const Source& src, std::size_t k, const Keys& q,
                            const std::vector<std::size_t>& want, double ns_per_tick) {
    RunResult r;
    LaneTimer timer(q.size(), ns_per_tick, k == 1);
    std::vector<std::size_t> out(q.size(), 0);
    PhasedKernel<Source, R, kPrefetch> kern{src, src.keys(), src.n(), ns_per_tick};
    const auto w0 = std::chrono::steady_clock::now();
    kern.run(q.data(), q.size(), k, out.data(), &r.counters, &timer);
    const auto w1 = std::chrono::steady_clock::now();
    sink(out.empty() ? 0 : out.back());
    r.mismatches = check_answers(out, want, q, &r.first_failure);
    r.checked = q.size();
    finalize(r, timer.samples(), std::chrono::duration<double, std::nano>(w1 - w0).count(), q.size(),
             ns_per_tick);
    return r;
}

// Pipelined engine (B4).
template <class Source, RankKernel R, bool kPrefetch>
RunResult run_pipelined_engine(const Source& src, std::size_t k, const Keys& q,
                               const std::vector<std::size_t>& want, double ns_per_tick) {
    RunResult r;
    LaneTimer timer(q.size(), ns_per_tick, k == 1);
    std::vector<std::size_t> out(q.size(), 0);
    PipelinedKernel<Source, R, kPrefetch> kern{src, src.keys(), src.n(), ns_per_tick};
    const auto w0 = std::chrono::steady_clock::now();
    kern.run(q.data(), q.size(), k, out.data(), &r.counters, &timer);
    const auto w1 = std::chrono::steady_clock::now();
    sink(out.empty() ? 0 : out.back());
    r.mismatches = check_answers(out, want, q, &r.first_failure);
    r.checked = q.size();
    finalize(r, timer.samples(), std::chrono::duration<double, std::nano>(w1 - w0).count(),
             q.size(), ns_per_tick);
    return r;
}

// ---------------------------------------------------------------------------
// Kernel dispatch
// ---------------------------------------------------------------------------
RunResult run_kernel(const std::string& id, const Context& ctx, const Keys& q,
                     const std::vector<std::size_t>& want, std::size_t k, double ns_per_tick) {
    const std::uint64_t* keys = ctx.keys();
    const std::size_t n = ctx.n();
    if (id == "binary.plain") {
        return run_plain_engine(q, want, ns_per_tick, [keys, n](std::uint64_t key) {
            return static_cast<std::size_t>(std::lower_bound(keys, keys + n, key) - keys);
        });
    }
    if (id == "binary.serial" || id == "binary.pf") {
        const BinaryStepper st(ctx.data);
        return run_kway_engine(st, id == "binary.pf", k, q, want, ns_per_tick);
    }
    if (id == "eytz.plain") {
        const EytzingerIndex& ix = *ctx.eytz;
        return run_plain_engine(q, want, ns_per_tick, [&ix](std::uint64_t key) {
            return ix.lower_bound(key);
        });
    }
    if (id == "eytz.serial" || id == "eytz.pf") {
        const EytzingerStepper st(*ctx.eytz);
        return run_kway_engine(st, id == "eytz.pf", k, q, want, ns_per_tick);
    }
    if (id == "pgm.plain") {
        const PGMIndexWrapper& ix = *ctx.pgm;
        return run_plain_engine(q, want, ns_per_tick, [&ix](std::uint64_t key) {
            return ix.lower_bound(key);
        });
    }
    if (id == "pgm.bin.serial" || id == "pgm.bin.pf") {
        const PgmStepper st(*ctx.pgm);
        return run_kway_engine(st, id == "pgm.bin.pf", k, q, want, ns_per_tick);
    }
    if (id == "pgm.simd" || id == "pgm.simd.full") {
        const PgmSource src(*ctx.pgm, keys);
        if (id == "pgm.simd") {
            return run_plain_engine(q, want, ns_per_tick, [&](std::uint64_t key) {
                KernelCounters c;
                const std::size_t v = simd_lookup_one<PgmSource, RankKernel::Simd>(src, keys, n, key, &c);
                return v;
            });
        }
        return run_plain_engine(q, want, ns_per_tick, [&](std::uint64_t key) {
            KernelCounters c;
            return simd_lookup_one<PgmSource, RankKernel::SimdFull>(src, keys, n, key, &c);
        });
    }
    if (id == "pgm.group" || id == "pgm.group.np") {
        const PgmSource src(*ctx.pgm, keys);
        if (id == "pgm.group") {
            return run_phased_engine<PgmSource, RankKernel::Simd, true>(src, k, q, want, ns_per_tick);
        }
        return run_phased_engine<PgmSource, RankKernel::Simd, false>(src, k, q, want, ns_per_tick);
    }
    if (id == "rmi.plain") {
        const TwoStageRMI& ix = *ctx.rmi;
        return run_plain_engine(q, want, ns_per_tick, [&ix](std::uint64_t key) {
            return ix.lower_bound(key);
        });
    }
    if (id == "rmi.bin.serial" || id == "rmi.bin.pf") {
        const RmiStepper st(*ctx.rmi);
        return run_kway_engine(st, id == "rmi.bin.pf", k, q, want, ns_per_tick);
    }
    if (id == "rmi.simd") {
        const RmiSource src(*ctx.rmi, keys);
        return run_plain_engine(q, want, ns_per_tick, [&](std::uint64_t key) {
            KernelCounters c;
            return simd_lookup_one<RmiSource, RankKernel::Simd>(src, keys, n, key, &c);
        });
    }
    if (id == "rmi.group" || id == "rmi.group.np") {
        const RmiSource src(*ctx.rmi, keys);
        if (id == "rmi.group") {
            return run_phased_engine<RmiSource, RankKernel::Simd, true>(src, k, q, want, ns_per_tick);
        }
        return run_phased_engine<RmiSource, RankKernel::Simd, false>(src, k, q, want, ns_per_tick);
    }
    if (id == "rmiroot.bin.serial" || id == "rmiroot.bin.pf") {
        const RmiRootSource src(*ctx.rmi, ctx.root, keys);
        const KernelStepper<RmiRootSource> st(src, keys, n);
        return run_kway_engine(st, id == "rmiroot.bin.pf", k, q, want, ns_per_tick);
    }
    if (id == "rmiroot.simd") {
        const RmiRootSource src(*ctx.rmi, ctx.root, keys);
        return run_plain_engine(q, want, ns_per_tick, [&](std::uint64_t key) {
            KernelCounters c;
            return simd_lookup_one<RmiRootSource, RankKernel::Simd>(src, keys, n, key, &c);
        });
    }
    if (id == "pgm.pipe" || id == "pgm.pipe.np") {
        const PgmSource src(*ctx.pgm, keys);
        if (id == "pgm.pipe") {
            return run_pipelined_engine<PgmSource, RankKernel::Simd, true>(src, k, q, want,
                                                                          ns_per_tick);
        }
        return run_pipelined_engine<PgmSource, RankKernel::Simd, false>(src, k, q, want,
                                                                       ns_per_tick);
    }
    if (id == "rmiroot.pipe") {
        const RmiRootSource src(*ctx.rmi, ctx.root, keys);
        return run_pipelined_engine<RmiRootSource, RankKernel::Simd, true>(src, k, q, want,
                                                                          ns_per_tick);
    }
    if (id == "rmiroot.group" || id == "rmiroot.group.np") {
        const RmiRootSource src(*ctx.rmi, ctx.root, keys);
        if (id == "rmiroot.group") {
            return run_phased_engine<RmiRootSource, RankKernel::Simd, true>(src, k, q, want,
                                                                            ns_per_tick);
        }
        return run_phased_engine<RmiRootSource, RankKernel::Simd, false>(src, k, q, want,
                                                                         ns_per_tick);
    }
    throw std::runtime_error("no dispatch for kernel: " + id);
}

// Index-only bytes per key of the structure a kernel draws its windows from.
double bytes_per_key(const std::string& id, const Context& ctx) {
    const std::size_t n = ctx.n();
    if (n == 0) {
        return 0.0;
    }
    const KernelInfo* ki = kernel_info(id);
    if (ki == nullptr) {
        return 0.0;
    }
    const std::string fam = ki->family;
    if (fam == "pgm") {
        return static_cast<double>(ctx.pgm->index_only_bytes()) / static_cast<double>(n);
    }
    if (fam == "rmi") {
        return static_cast<double>(ctx.rmi->index_only_bytes()) / static_cast<double>(n);
    }
    if (fam == "rmiroot") {
        return static_cast<double>(ctx.rmi->index_only_bytes() + ctx.root.size_bytes()) /
               static_cast<double>(n);
    }
    if (fam == "eytzinger") {
        return static_cast<double>(ctx.eytz->index_only_bytes()) / static_cast<double>(n);
    }
    return 0.0;
}

// ---------------------------------------------------------------------------
// Oracle positions
// ---------------------------------------------------------------------------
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
// Records
// ---------------------------------------------------------------------------
struct Record {
    std::string dataset;
    std::size_t n = 0;
    std::string kernel;
    std::string family;
    std::string engine;
    std::string last_mile;
    std::size_t k = 1;
    std::string kind;
    std::size_t rep = 0;
    double bytes_per_key = 0.0;
    RunResult run;
};

struct GroupKey {
    std::string dataset;
    std::string kernel;
    std::size_t k = 0;
    std::string kind;
    bool operator<(const GroupKey& o) const {
        if (dataset != o.dataset) return dataset < o.dataset;
        if (kernel != o.kernel) return kernel < o.kernel;
        if (kind != o.kind) return kind < o.kind;
        return k < o.k;
    }
};

struct GroupSummary {
    GroupKey key;
    std::string family;
    std::string engine;
    std::size_t reps = 0;
    SpreadStats mean_ns;
    SpreadStats p50_ns;
    SpreadStats p99_ns;
    SpreadStats throughput;
    double iqr_rel = 0.0;
    bool noisy = false;
    double bytes_per_key = 0.0;
    double model_ns_per_q = 0.0;
    double prefetch_ns_per_q = 0.0;
    double lastmile_ns_per_q = 0.0;
    std::size_t fallbacks = 0;
    std::size_t prefetches = 0;
    std::size_t dedup_hits = 0;
    std::size_t checked = 0;
    double window_lines_per_q = 0.0;
};

std::vector<GroupSummary> summarize_groups(const std::vector<Record>& records, double iqr_max_rel) {
    std::vector<GroupKey> keys;
    keys.reserve(records.size());
    for (const Record& r : records) {
        keys.push_back(GroupKey{r.dataset, r.kernel, r.k, r.kind});
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end(),
                           [](const GroupKey& a, const GroupKey& b) {
                               return !(a < b) && !(b < a);
                           }),
               keys.end());
    std::vector<GroupSummary> out;
    for (const GroupKey& key : keys) {
        std::vector<double> mean_ns, p50s, p99s, tput;
        GroupSummary g;
        g.key = key;
        for (const Record& r : records) {
            if (r.dataset == key.dataset && r.kernel == key.kernel && r.k == key.k &&
                r.kind == key.kind) {
                mean_ns.push_back(r.run.stats.mean);
                p50s.push_back(r.run.stats.p50);
                p99s.push_back(r.run.stats.p99);
                tput.push_back(r.run.throughput);
                g.family = r.family;
                g.engine = r.engine;
                g.bytes_per_key = r.bytes_per_key;
                g.model_ns_per_q += r.run.model_ns_per_q;
                g.prefetch_ns_per_q += r.run.prefetch_ns_per_q;
                g.lastmile_ns_per_q += r.run.lastmile_ns_per_q;
                g.fallbacks += r.run.counters.fallbacks;
                g.prefetches += r.run.counters.prefetches;
                g.dedup_hits += r.run.counters.dedup_hits;
                g.window_lines_per_q += r.run.counters.window_lines;
                g.checked += r.run.checked;
            }
        }
        const double reps = static_cast<double>(mean_ns.size());
        if (reps > 0.0) {
            g.model_ns_per_q /= reps;
            g.prefetch_ns_per_q /= reps;
            g.lastmile_ns_per_q /= reps;
            g.window_lines_per_q /= static_cast<double>(std::max<std::size_t>(1, g.checked));
        }
        g.reps = mean_ns.size();
        g.mean_ns = spread(mean_ns);
        g.p50_ns = spread(p50s);
        g.p99_ns = spread(p99s);
        g.throughput = spread(tput);
        g.iqr_rel = g.mean_ns.median > 0.0 ? g.mean_ns.iqr / g.mean_ns.median : 0.0;
        g.noisy = g.reps > 1 && g.iqr_rel > iqr_max_rel;
        out.push_back(g);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Receipt writers
// ---------------------------------------------------------------------------
void write_csv(const std::string& path, const std::vector<Record>& records) {
    if (path.empty()) {
        return;
    }
    ensure_parent_dir(path);
    std::error_code ec;
    const bool fresh =
        !std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) == 0;
    std::ofstream out(path, std::ios::app);
    if (!out) {
        throw std::runtime_error("cannot open CSV: " + path);
    }
    if (fresh) {
        out << "dataset,n,kernel,family,engine,last_mile,k,kind,rep,count,mean_ns,p50_ns,p95_ns,"
               "p99_ns,min_ns,max_ns,wall_ns,throughput_q_per_ns,fallbacks,probes,"
               "prefetches,dedup_hits,window_lines_per_q,model_ns_per_q,prefetch_ns_per_q,"
               "lastmile_ns_per_q,index_bytes_per_key,mismatches\n";
    }
    for (const Record& r : records) {
        const double q = static_cast<double>(std::max<std::size_t>(1, r.run.checked));
        out << r.dataset << ',' << r.n << ',' << r.kernel << ',' << r.family << ',' << r.engine
            << ',' << r.last_mile << ',' << r.k << ',' << r.kind << ',' << r.rep << ','
            << r.run.stats.count << ',' << jnum(r.run.stats.mean) << ',' << jnum(r.run.stats.p50)
            << ',' << jnum(r.run.stats.p95) << ',' << jnum(r.run.stats.p99) << ','
            << jnum(r.run.stats.min) << ',' << jnum(r.run.stats.max) << ',' << jnum(r.run.wall_ns)
            << ',' << jnum(r.run.throughput) << ',' << r.run.counters.fallbacks << ','
            << r.run.probes << ',' << r.run.counters.prefetches << ',' << r.run.counters.dedup_hits
            << ',' << jnum(static_cast<double>(r.run.counters.window_lines) / q) << ','
            << jnum(r.run.model_ns_per_q) << ',' << jnum(r.run.prefetch_ns_per_q) << ','
            << jnum(r.run.lastmile_ns_per_q) << ',' << jnum(r.bytes_per_key) << ','
            << r.run.mismatches << '\n';
    }
}

struct Metadata {
    std::string tag;
    std::string mode;
    std::string git_sha;
    std::string git_branch;
    std::string timestamp;
    std::string dataset;
    std::size_t n = 0;
    std::uint64_t seed = 42;
    std::size_t queries = 0;
    std::size_t reps = 0;
    std::size_t warmup = 0;
    std::vector<std::size_t> ks;
    std::vector<std::string> kinds;
    std::vector<std::string> kernels;
    double tsc_ghz = 0.0;
    double ns_per_tick = 1.0;
    std::size_t pgm_eps = 0;
    std::size_t pgm_actual_eps = 0;
    std::size_t rmi_buckets = 0;
    std::size_t rmi_root_segments = 0;
    std::size_t oracle_checked = 0;
    std::size_t oracle_mismatches = 0;
    std::string oracle_first_failure;
    std::vector<std::pair<std::string, double>> space; // label -> bytes/key
    double eytz_build_ms = 0.0;
    double pgm_build_ms = 0.0;
    double rmi_build_ms = 0.0;
    double root_build_ms = 0.0;
};

void write_space_json(std::ostream& out, const std::vector<std::pair<std::string, double>>& space) {
    out << "[";
    for (std::size_t i = 0; i < space.size(); ++i) {
        out << (i ? ", " : "") << "{\"label\": " << jstr(space[i].first)
            << ", \"index_bytes_per_key\": " << jnum(space[i].second) << "}";
    }
    out << "]";
}

void write_receipt(const std::string& path, const Options& opt, const Gate& gate,
                   const Metadata& md, const std::vector<Record>& records,
                   const std::vector<GroupSummary>& groups, bool valid,
                   const std::string& invalid_reason) {
    ensure_parent_dir(path);
    std::ofstream out(path);
    if (!out) {
        throw std::runtime_error("cannot write receipt: " + path);
    }
    out << "{\n  \"schema\": \"epsdelta.frontier.kernels/1\",\n";
    out << "  \"tag\": " << jstr(md.tag) << ",\n";
    out << "  \"mode\": " << jstr(md.mode) << ",\n";
    out << "  \"metadata\": {\n";
    out << "    \"git_sha\": " << jstr(md.git_sha) << ", \"git_branch\": " << jstr(md.git_branch)
        << ", \"timestamp\": " << jstr(md.timestamp)
        << ", \"hostname\": " << jstr(read_hostname()) << ", \"nproc\": " << sysconf(_SC_NPROCESSORS_ONLN)
        << ",\n";
    out << "    \"dataset\": " << jstr(md.dataset) << ", \"n\": " << md.n
        << ", \"seed\": " << md.seed << ", \"queries_per_kind\": " << md.queries
        << ", \"reps\": " << md.reps << ", \"warmup\": " << md.warmup << ",\n";
    out << "    \"ks\": [";
    for (std::size_t i = 0; i < md.ks.size(); ++i) {
        out << (i ? ", " : "") << md.ks[i];
    }
    out << "], \"kinds\": [";
    for (std::size_t i = 0; i < md.kinds.size(); ++i) {
        out << (i ? ", " : "") << jstr(md.kinds[i]);
    }
    out << "],\n    \"kernels\": [";
    for (std::size_t i = 0; i < md.kernels.size(); ++i) {
        out << (i ? ", " : "") << jstr(md.kernels[i]);
    }
    out << "],\n";
    out << "    \"pgm_eps\": " << md.pgm_eps << ", \"pgm_actual_eps\": " << md.pgm_actual_eps
        << ", \"rmi_buckets\": " << md.rmi_buckets
        << ", \"rmi_root_segments\": " << md.rmi_root_segments << ",\n";
    out << "    \"timer\": \"lfence+rdtsc\", \"ns_per_tick\": " << jnum(md.ns_per_tick)
        << ", \"tsc_ghz\": " << jnum(md.tsc_ghz) << ",\n";
    out << "    \"loadavg_before\": " << jstr(gate.load_before.raw)
        << ", \"loadavg_after\": " << jstr(gate.load_after.raw) << ",\n";
    out << "    \"loadavg_1m_effective_before\": " << jnum(gate.load_before.one - 1.0)
        << ", \"loadavg_1m_effective_after\": " << jnum(gate.load_after.one - 1.0)
        << ", \"self_thread_correction\": 1.0, \"max_load_threshold\": " << jnum(opt.max_load)
        << ",\n";
    out << "    \"max_competitor_pct_threshold\": " << jnum(opt.max_competitor_pct)
        << ", \"max_competitor_pcpu_before\": " << jnum(gate.competitors_before.max_pcpu)
        << ",\n    \"competitors_before\": [";
    for (std::size_t i = 0; i < gate.competitors_before.top.size(); ++i) {
        out << (i ? ", " : "") << "{\"pcpu\": " << jnum(gate.competitors_before.top[i].pcpu)
            << ", \"args\": " << jstr(gate.competitors_before.top[i].args) << "}";
    }
    out << "],\n";
    out << "    \"governor_before\": " << jstr(gate.governor_before)
        << ", \"governor_after\": " << jstr(gate.governor_after)
        << ", \"epp_before\": " << jstr(gate.epp_before) << ", \"epp_after\": " << jstr(gate.epp_after)
        << ",\n";
    out << "    \"freq_khz_before\": {\"min\": " << gate.freq_before.min_khz
        << ", \"max\": " << gate.freq_before.max_khz << ", \"mean\": " << jnum(gate.freq_before.mean_khz)
        << "}, \"freq_khz_after\": {\"min\": " << gate.freq_after.min_khz
        << ", \"max\": " << gate.freq_after.max_khz << "},\n";
    out << "    \"pinned_cpu\": " << opt.pin_core << ", \"oracle_checked\": " << md.oracle_checked
        << ", \"oracle_mismatches\": " << md.oracle_mismatches
        << ", \"oracle_first_failure\": " << jstr(md.oracle_first_failure) << ",\n";
    out << "    \"index_bytes_per_key\": ";
    write_space_json(out, md.space);
    out << ",\n";
    out << "    \"index_build_ms\": {\"eytzinger\": " << jnum(md.eytz_build_ms)
        << ", \"pgm\": " << jnum(md.pgm_build_ms) << ", \"rmi\": " << jnum(md.rmi_build_ms)
        << ", \"root\": " << jnum(md.root_build_ms) << "},\n";
    out << "    \"valid\": " << (valid ? "true" : "false")
        << ", \"invalid_reason\": " << jstr(invalid_reason) << "\n  },\n";

    out << "  \"records\": [\n";
    for (std::size_t i = 0; i < records.size(); ++i) {
        const Record& r = records[i];
        out << "    {\"dataset\": " << jstr(r.dataset) << ", \"n\": " << r.n
            << ", \"kernel\": " << jstr(r.kernel) << ", \"family\": " << jstr(r.family)
            << ", \"engine\": " << jstr(r.engine) << ", \"last_mile\": " << jstr(r.last_mile)
            << ", \"k\": " << r.k << ", \"kind\": " << jstr(r.kind) << ", \"rep\": " << r.rep
            << ", \"count\": " << r.run.stats.count << ", \"mean_ns\": " << jnum(r.run.stats.mean)
            << ", \"p50_ns\": " << jnum(r.run.stats.p50) << ", \"p95_ns\": " << jnum(r.run.stats.p95)
            << ", \"p99_ns\": " << jnum(r.run.stats.p99) << ", \"min_ns\": " << jnum(r.run.stats.min)
            << ", \"max_ns\": " << jnum(r.run.stats.max) << ", \"wall_ns\": " << jnum(r.run.wall_ns)
            << ", \"throughput_q_per_ns\": " << jnum(r.run.throughput)
            << ", \"fallbacks\": " << r.run.counters.fallbacks << ", \"probes\": " << r.run.probes
            << ", \"model_calls\": " << r.run.counters.model_calls
            << ", \"rank_blocks\": " << r.run.counters.rank_blocks
            << ", \"prefetches\": " << r.run.counters.prefetches
            << ", \"dedup_hits\": " << r.run.counters.dedup_hits
            << ", \"window_lines\": " << r.run.counters.window_lines
            << ", \"model_ns_per_q\": " << jnum(r.run.model_ns_per_q)
            << ", \"prefetch_ns_per_q\": " << jnum(r.run.prefetch_ns_per_q)
            << ", \"lastmile_ns_per_q\": " << jnum(r.run.lastmile_ns_per_q)
            << ", \"index_bytes_per_key\": " << jnum(r.bytes_per_key)
            << ", \"mismatches\": " << r.run.mismatches << "}";
        out << (i + 1 < records.size() ? ",\n" : "\n");
    }
    out << "  ],\n";

    out << "  \"summary\": [\n";
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const GroupSummary& g = groups[i];
        out << "    {\"dataset\": " << jstr(g.key.dataset) << ", \"kernel\": " << jstr(g.key.kernel)
            << ", \"family\": " << jstr(g.family) << ", \"engine\": " << jstr(g.engine)
            << ", \"k\": " << g.key.k << ", \"kind\": " << jstr(g.key.kind)
            << ", \"reps\": " << g.reps << ", \"mean_ns_median\": " << jnum(g.mean_ns.median)
            << ", \"mean_ns_q1\": " << jnum(g.mean_ns.q1) << ", \"mean_ns_q3\": " << jnum(g.mean_ns.q3)
            << ", \"mean_ns_iqr\": " << jnum(g.mean_ns.iqr) << ", \"mean_ns_min\": " << jnum(g.mean_ns.min)
            << ", \"mean_ns_max\": " << jnum(g.mean_ns.max) << ", \"p50_ns_median\": " << jnum(g.p50_ns.median)
            << ", \"p99_ns_median\": " << jnum(g.p99_ns.median)
            << ", \"throughput_q_per_ns_median\": " << jnum(g.throughput.median)
            << ", \"iqr_rel\": " << jnum(g.iqr_rel) << ", \"noisy\": " << (g.noisy ? "true" : "false")
            << ", \"index_bytes_per_key\": " << jnum(g.bytes_per_key)
            << ", \"model_ns_per_q\": " << jnum(g.model_ns_per_q)
            << ", \"prefetch_ns_per_q\": " << jnum(g.prefetch_ns_per_q)
            << ", \"lastmile_ns_per_q\": " << jnum(g.lastmile_ns_per_q)
            << ", \"fallbacks\": " << g.fallbacks << ", \"prefetches\": " << g.prefetches
            << ", \"dedup_hits\": " << g.dedup_hits
            << ", \"window_lines_per_q\": " << jnum(g.window_lines_per_q) << "}";
        out << (i + 1 < groups.size() ? ",\n" : "\n");
    }
    out << "  ]\n}\n";
}

// ---------------------------------------------------------------------------
// Modes
// ---------------------------------------------------------------------------
Metadata base_metadata(const Options& opt, const TimerCalib& calib, const std::string& mode) {
    Metadata md;
    md.tag = opt.tag;
    md.mode = mode;
    md.git_sha = git_field("HEAD");
    md.git_branch = git_field("--abbrev-ref HEAD");
    md.timestamp = iso_now();
    md.seed = opt.seed;
    md.queries = opt.queries;
    md.reps = opt.reps;
    md.warmup = opt.warmup;
    md.ks = opt.ks;
    md.kinds = opt.kinds;
    md.kernels = split_csv(opt.kernels_csv);
    md.tsc_ghz = calib.tsc_ghz;
    md.ns_per_tick = calib.ns_per_tick;
    md.pgm_eps = opt.pgm_eps;
    md.rmi_buckets = opt.rmi_buckets;
    md.rmi_root_segments = opt.rmi_root_segments;
    return md;
}

void fill_space(Metadata& md, const Context& ctx) {
    md.space.clear();
    const double n = static_cast<double>(std::max<std::size_t>(1, ctx.n()));
    if (ctx.have_eytz) {
        md.space.emplace_back("eytzinger-rank-table",
                              static_cast<double>(ctx.eytz->index_only_bytes()) / n);
    }
    if (ctx.have_pgm) {
        md.space.emplace_back("pgm(eps=" + std::to_string(ctx.pgm->actual_epsilon()) + ")",
                              static_cast<double>(ctx.pgm->index_only_bytes()) / n);
    }
    if (ctx.have_rmi) {
        md.space.emplace_back("rmi(b=" + std::to_string(ctx.rmi->bucket_count()) + ")",
                              static_cast<double>(ctx.rmi->index_only_bytes()) / n);
        if (ctx.have_root) {
            md.space.emplace_back(
                "rmi(b=" + std::to_string(ctx.rmi->bucket_count()) + ")+root(" +
                    std::to_string(ctx.root.segment_count()) + ")",
                static_cast<double>(ctx.rmi->index_only_bytes() + ctx.root.size_bytes()) / n);
        }
    }
    md.space.emplace_back("binary", 0.0);
}

int run_sweep(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    Gate gate;
    gate.governor_before = read_governor();
    gate.epp_before = read_epp();
    gate.freq_before = read_freqs();
    gate.load_before = read_loadavg();
    gate.competitors_before = snapshot_competitors();
    gate.idle_before_ns = idle_null_floor_ns(calib);
    gate_check(gate, opt, "before");

    Metadata md = base_metadata(opt, calib, "sweep");
    if (!gate.ok) {
        std::fprintf(stderr, "gate: REFUSING to time: %s\n", gate.reason.c_str());
        write_receipt(opt.out, opt, gate, md, {}, {}, false, gate.reason);
        return 3;
    }

    std::vector<Record> records;
    std::size_t total_checked = 0;
    std::size_t total_mismatches = 0;
    std::string first_failure;

    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        Keys loaded = load_prefix(file, opt.n_limit);
        const PrepareStats prep = sort_and_dedup(loaded);
        if (!prep.was_sorted || prep.duplicates_removed > 0) {
            std::fprintf(stderr, "note: %s sorted+deduped (%zu duplicates removed)\n", file.c_str(),
                         prep.duplicates_removed);
        }
        Context ctx = build_context(opt, std::move(loaded));
        md.dataset = dataset;
        md.n = ctx.n();
        if (ctx.have_pgm) {
            md.pgm_actual_eps = ctx.pgm->actual_epsilon();
        }
        fill_space(md, ctx);
        md.eytz_build_ms = ctx.eytz_build_ms;
        md.pgm_build_ms = ctx.pgm_build_ms;
        md.rmi_build_ms = ctx.rmi_build_ms;
        md.root_build_ms = ctx.root_build_ms;
        if (opt.loud) {
            std::fprintf(stderr, "%s n=%zu binaries built (pgm %.1f ms, rmi %.1f ms, root %.1f ms)\n",
                         dataset.c_str(), ctx.n(), ctx.pgm_build_ms, ctx.rmi_build_ms,
                         ctx.root_build_ms);
        }

        struct KindSet {
            std::string name;
            Keys keys;
            std::vector<std::size_t> expected;
        };
        const QuerySets qs = generate_queries(ctx.data, opt.queries, opt.seed);
        std::vector<KindSet> kinds;
        for (const std::string& k : opt.kinds) {
            if (k == "existing") {
                kinds.push_back(KindSet{"existing", qs.existing, {}});
            } else if (k == "missing") {
                kinds.push_back(KindSet{"missing", qs.missing, {}});
            } else {
                throw std::runtime_error("unknown kind: " + k);
            }
        }
        for (KindSet& ks : kinds) {
            ks.expected = oracle_positions(ctx.data, ks.keys);
        }

        // Warmup: a full pass over every (kernel, k) the sweep will time, so
        // the first measured repetition does not pay page-cache first touch,
        // cpufreq ramp or query-buffer faults.
        for (std::size_t w = 0; w < opt.warmup; ++w) {
            for (const std::string& id : split_csv(opt.kernels_csv)) {
                for (KindSet& ks : kinds) {
                    for (std::size_t k : opt.ks) {
                        RunResult warm =
                            run_kernel(id, ctx, ks.keys, ks.expected, k, calib.ns_per_tick);
                        total_checked += warm.checked;
                        total_mismatches += warm.mismatches;
                        if (warm.mismatches > 0 && first_failure.empty()) {
                            first_failure = id + " " + ks.name + " warmup: " + warm.first_failure;
                        }
                    }
                }
            }
        }
        if (total_mismatches > 0) {
            std::fprintf(stderr, "oracle: MISMATCH during warmup: %s\n", first_failure.c_str());
            md.oracle_checked = total_checked;
            md.oracle_mismatches = total_mismatches;
            md.oracle_first_failure = first_failure;
            write_receipt(opt.out, opt, gate, md, {}, {}, false,
                          "oracle mismatch: " + first_failure);
            return 4;
        }

        // Repetition-major: every kernel/k is re-measured inside each rep so
        // paired comparisons happen inside one window.
        const std::vector<std::string> ids = split_csv(opt.kernels_csv);
        // Rotate the kernel order by rep * stride so a kernel does not always
        // occupy the same position inside the window; a positional drift
        // (frequency ramp, cache warming) then cancels in the median instead
        // of biasing one kernel. stride is chosen to spread the reps.
        const std::size_t stride =
            std::max<std::size_t>(1, ids.size() / std::max<std::size_t>(1, opt.reps));
        for (std::size_t rep = 0; rep < opt.reps; ++rep) {
            for (KindSet& ks : kinds) {
                for (std::size_t k : opt.ks) {
                    // k-major, kernel-minor: every kernel at a given k is
                    // measured back to back, a few hundred milliseconds apart,
                    // so a slow drift across the window (the plain kernels show
                    // up to 9 percent over one rep) lands on all kernels of a k
                    // equally and cancels in the paired ratio.
                    for (std::size_t pos = 0; pos < ids.size(); ++pos) {
                        const std::string& id = ids[(pos + rep * stride) % ids.size()];
                        const KernelInfo* ki = kernel_info(id);
                        Record r;
                        r.dataset = dataset;
                        r.n = ctx.n();
                        r.kernel = id;
                        r.family = ki->family;
                        r.engine = ki->engine;
                        r.last_mile = ki->last_mile;
                        r.k = k;
                        r.kind = ks.name;
                        r.rep = rep;
                        r.bytes_per_key = bytes_per_key(id, ctx);
                        r.run = run_kernel(id, ctx, ks.keys, ks.expected, k, calib.ns_per_tick);
                        total_checked += r.run.checked;
                        total_mismatches += r.run.mismatches;
                        if (r.run.mismatches > 0 && first_failure.empty()) {
                            first_failure = id + " " + ks.name + " k=" + std::to_string(k) +
                                            ": " + r.run.first_failure;
                        }
                        if (opt.loud) {
                            std::fprintf(stderr,
                                         "%s %-18s k=%-2zu %-8s rep%zu mean %9.2f ns p99 %9.2f "
                                         "tput %.5f q/ns fb %zu\n",
                                         dataset.c_str(), id.c_str(), k, ks.name.c_str(), rep,
                                         r.run.stats.mean, r.run.stats.p99, r.run.throughput,
                                         r.run.counters.fallbacks);
                        }
                        records.push_back(std::move(r));
                    }
                }
            }
        }

        gate.load_after = read_loadavg();
        gate.freq_after = read_freqs();
        gate.governor_after = read_governor();
        gate.epp_after = read_epp();
        gate.idle_after_ns = idle_null_floor_ns(calib);
        gate_check(gate, opt, "after");
        bool valid = gate.ok;
        std::string reason = gate.reason;
        if (valid && gate.idle_before_ns > 0.0 && gate.idle_after_ns / gate.idle_before_ns > 2.0) {
            reason = "idle floor drifted " + jnum(gate.idle_after_ns / gate.idle_before_ns) + "x";
        }
        if (total_mismatches > 0) {
            valid = false;
            reason = "oracle mismatch: " + first_failure;
        }
        md.oracle_checked = total_checked;
        md.oracle_mismatches = total_mismatches;
        md.oracle_first_failure = first_failure;

        const std::vector<GroupSummary> groups = summarize_groups(records, opt.iqr_max_rel);
        write_receipt(opt.out, opt, gate, md, records, groups, valid, reason);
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
                     "done: %s n=%zu records=%zu groups=%zu noisy=%zu checked=%zu mismatches=%zu "
                     "valid=%s receipt=%s\n",
                     dataset.c_str(), ctx.n(), records.size(), groups.size(), noisy, total_checked,
                     total_mismatches, valid ? "true" : "false", opt.out.c_str());
        if (total_mismatches > 0) {
            return 4;
        }
        if (!valid) {
            return 3;
        }
    }
    gate.load_after = read_loadavg();
    gate.governor_after = read_governor();
    return 0;
}

// --verify-only: the 10M-query bar. Every kernel at several k, both kinds, on
// verify_queries queries each, no timing.
int run_verify_only(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    Gate gate;
    gate.governor_before = read_governor();
    gate.epp_before = read_epp();
    gate.freq_before = read_freqs();
    gate.load_before = read_loadavg();
    gate.competitors_before = snapshot_competitors();
    Metadata md = base_metadata(opt, calib, "verify-only");
    const std::vector<std::size_t> vks{1, 8, 32};
    md.ks = vks;
    md.queries = opt.verify_queries;
    md.reps = 1;

    std::size_t checked = 0;
    std::size_t mismatches = 0;
    std::string first_failure;
    std::vector<Record> records;
    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        Keys loaded = load_prefix(file, opt.n_limit);
        sort_and_dedup(loaded);
        Context ctx = build_context(opt, std::move(loaded));
        md.dataset = dataset;
        md.n = ctx.n();
        if (ctx.have_pgm) {
            md.pgm_actual_eps = ctx.pgm->actual_epsilon();
        }
        fill_space(md, ctx);
        const QuerySets qs = generate_queries(ctx.data, opt.verify_queries, opt.seed);
        std::vector<std::pair<std::string, const Keys*>> kinds;
        if (std::find(opt.kinds.begin(), opt.kinds.end(), "existing") != opt.kinds.end()) {
            kinds.emplace_back("existing", &qs.existing);
        }
        if (std::find(opt.kinds.begin(), opt.kinds.end(), "missing") != opt.kinds.end()) {
            kinds.emplace_back("missing", &qs.missing);
        }
        for (const std::string& id : split_csv(opt.kernels_csv)) {
            const KernelInfo* ki = kernel_info(id);
            for (const auto& kind : kinds) {
                const std::vector<std::size_t> expected = oracle_positions(ctx.data, *kind.second);
                for (std::size_t k : vks) {
                    RunResult r = run_kernel(id, ctx, *kind.second, expected, k, calib.ns_per_tick);
                    checked += r.checked;
                    mismatches += r.mismatches;
                    if (r.mismatches > 0 && first_failure.empty()) {
                        first_failure = id + " " + kind.first + " k=" + std::to_string(k) + ": " +
                                        r.first_failure;
                    }
                    Record rec;
                    rec.dataset = dataset;
                    rec.n = ctx.n();
                    rec.kernel = id;
                    rec.family = ki->family;
                    rec.engine = ki->engine;
                    rec.last_mile = ki->last_mile;
                    rec.k = k;
                    rec.kind = kind.first;
                    rec.rep = 0;
                    rec.bytes_per_key = bytes_per_key(id, ctx);
                    rec.run = r;
                    records.push_back(std::move(rec));
                }
            }
            std::fprintf(stderr, "verified %-18s %s checked=%zu mismatches=%zu\n", id.c_str(),
                         dataset.c_str(), checked, mismatches);
            if (mismatches > 0) {
                break;
            }
        }
        if (mismatches > 0) {
            break;
        }
    }
    gate.load_after = read_loadavg();
    md.oracle_checked = checked;
    md.oracle_mismatches = mismatches;
    md.oracle_first_failure = first_failure;
    write_receipt(opt.out, opt, gate, md, records, {}, mismatches == 0,
                  mismatches == 0 ? std::string() : ("oracle mismatch: " + first_failure));
    std::fprintf(stderr, "verify-only: checked=%zu mismatches=%zu\n", checked, mismatches);
    return mismatches == 0 ? 0 : 4;
}

// --space: index-only bytes per key for every candidate point.
int run_space(const Options& opt) {
    struct Row {
        std::string label;
        std::size_t bytes = 0;
        double build_ms = 0.0;
    };
    std::vector<Row> rows;
    // The published baselines are in the list (pgm eps=64, rmi B=16384); the
    // neighbours bracket the space/cline trade so the bar can be read at 15%.
    const std::vector<std::size_t> eps_list{16, 64, 256};
    const std::vector<std::size_t> bucket_list{4096, 16384, 65536};
    std::string dataset;
    std::size_t n = 0;
    std::size_t actual_eps = 0;
    for (const std::string& file : opt.files) {
        dataset = std::filesystem::path(file).stem().string();
        Keys data = load_prefix(file, opt.n_limit);
        sort_and_dedup(data);
        n = data.size();
        {
            auto t0 = std::chrono::steady_clock::now();
            EytzingerIndex ix;
            ix.build(data);
            rows.push_back(Row{"eytzinger-rank-table", ix.index_only_bytes(),
                               std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count()});
        }
        for (std::size_t eps : eps_list) {
            auto t0 = std::chrono::steady_clock::now();
            PGMIndexWrapper ix(eps);
            ix.build(data);
            actual_eps = ix.actual_epsilon();
            rows.push_back(Row{"pgm(eps=" + std::to_string(ix.actual_epsilon()) + ")",
                               ix.index_only_bytes(),
                               std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count()});
        }
        for (std::size_t b : bucket_list) {
            auto t0 = std::chrono::steady_clock::now();
            TwoStageRMI ix(TwoStageRMI::Params{b, LastMileMode::Binary});
            ix.build(data);
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0)
                                  .count();
            rows.push_back(Row{"rmi(b=" + std::to_string(ix.bucket_count()) + ")",
                               ix.index_only_bytes(), ms});
            RmiRootModel root;
            root.build(ix.buckets(), opt.rmi_root_segments);
            rows.push_back(Row{"rmi(b=" + std::to_string(ix.bucket_count()) + ")+root(" +
                                   std::to_string(root.segment_count()) + ")",
                               ix.index_only_bytes() + root.size_bytes(), ms});
        }
        rows.push_back(Row{"binary", 0, 0.0});
    }
    ensure_parent_dir(opt.out);
    std::ofstream out(opt.out);
    out << "{\n  \"schema\": \"epsdelta.frontier.kernels.space/1\",\n";
    out << "  \"metadata\": {\"dataset\": " << jstr(dataset) << ", \"n\": " << n
        << ", \"git_sha\": " << jstr(git_field("HEAD"))
        << ", \"git_branch\": " << jstr(git_field("--abbrev-ref HEAD"))
        << ", \"timestamp\": " << jstr(iso_now())
        << ", \"hostname\": " << jstr(read_hostname())
        << ", \"rmi_root_segments\": " << opt.rmi_root_segments
        << ", \"pgm_requested_eps\": " << opt.pgm_eps << "},\n";
    out << "  \"rows\": [\n";
    for (std::size_t i = 0; i < rows.size(); ++i) {
        out << "    {\"label\": " << jstr(rows[i].label) << ", \"index_only_bytes\": " << rows[i].bytes
            << ", \"total_bytes\": " << (rows[i].bytes + n * sizeof(std::uint64_t))
            << ", \"index_bytes_per_key\": "
            << jnum(n == 0 ? 0.0 : static_cast<double>(rows[i].bytes) / static_cast<double>(n))
            << ", \"build_ms\": " << jnum(rows[i].build_ms) << "}"
            << (i + 1 < rows.size() ? ",\n" : "\n");
        std::printf("%-40s %12zu B  %.4f B/key\n", rows[i].label.c_str(), rows[i].bytes,
                    n == 0 ? 0.0 : static_cast<double>(rows[i].bytes) / static_cast<double>(n));
    }
    out << "  ]\n}\n";
    (void)actual_eps;
    std::fprintf(stderr, "space: %zu rows -> %s\n", rows.size(), opt.out.c_str());
    return 0;
}

// --b3-sweep: measured per-point window geometry and the analytic line model
// next to it. Each point runs the phased kernel at k=1 and k=32 so the
// prediction can be checked against latency, and records the measured
// window geometry (median window width over the query set).
int run_b3_sweep(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    Gate gate;
    gate.governor_before = read_governor();
    gate.epp_before = read_epp();
    gate.freq_before = read_freqs();
    gate.load_before = read_loadavg();
    gate.competitors_before = snapshot_competitors();
    gate.idle_before_ns = idle_null_floor_ns(calib);
    gate_check(gate, opt, "before");
    Metadata md = base_metadata(opt, calib, "b3-sweep");
    if (!gate.ok) {
        std::fprintf(stderr, "gate: REFUSING to time: %s\n", gate.reason.c_str());
        write_receipt(opt.out, opt, gate, md, {}, {}, false, gate.reason);
        return 3;
    }
    const std::vector<std::size_t> eps_list{4, 16, 64, 256};
    const std::vector<std::size_t> bucket_list{1024, 4096, 16384, 65536};
    const std::size_t k_grid[] = {1, 32};

    ensure_parent_dir(opt.out);
    std::ofstream out(opt.out);
    out << "{\n  \"schema\": \"epsdelta.frontier.kernels.b3/1\",\n";
    out << "  \"metadata\": {\"git_sha\": " << jstr(git_field("HEAD"))
        << ", \"git_branch\": " << jstr(git_field("--abbrev-ref HEAD"))
        << ", \"timestamp\": " << jstr(iso_now())
        << ", \"hostname\": " << jstr(read_hostname())
        << ", \"nproc\": " << sysconf(_SC_NPROCESSORS_ONLN)
        << ", \"loadavg_before\": " << jstr(gate.load_before.raw)
        << ", \"loadavg_after\": " << jstr(gate.load_after.raw)
        << ", \"governor_before\": " << jstr(gate.governor_before)
        << ", \"epp_before\": " << jstr(gate.epp_before)
        << ", \"tsc_ghz\": " << jnum(calib.tsc_ghz)
        << ", \"seed\": " << opt.seed << ", \"queries\": " << opt.queries
        << ", \"reps\": " << opt.reps << ", \"pinned_cpu\": " << opt.pin_core << "},\n";
    out << "  \"points\": [\n";
    bool first = true;
    std::size_t checked = 0;
    std::size_t mismatches = 0;
    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        Keys data = load_prefix(file, opt.n_limit);
        sort_and_dedup(data);
        const std::size_t n = data.size();
        const QuerySets qs = generate_queries(data, opt.queries, opt.seed);
        const std::vector<std::size_t> expected = oracle_positions(data, qs.existing);

        auto measure_point = [&](const std::string& label, EpsilonPoint pt, auto build_source) {
            // Window geometry over the query set.
            std::vector<std::size_t> widths;
            widths.reserve(qs.existing.size());
            for (std::uint64_t q : qs.existing) {
                const Stage1Result r = build_source.stage1(q);
                if (!r.resolved) {
                    widths.push_back(r.hi - r.lo);
                }
            }
            std::sort(widths.begin(), widths.end());
            const std::size_t med =
                widths.empty() ? 0 : widths[widths.size() / 2];
            const std::size_t p99 = widths.empty() ? 0 : widths[(widths.size() * 99) / 100];
            pt.window_keys = med;
            const double med_lines = expected_window_lines(med);
            for (std::size_t k : k_grid) {
                std::vector<double> means, lats;
                for (std::size_t rep = 0; rep < opt.reps; ++rep) {
                    RunResult r = run_phased_engine<decltype(build_source), RankKernel::Simd, true>(
                        build_source, k, qs.existing, expected, calib.ns_per_tick);
                    checked += r.checked;
                    mismatches += r.mismatches;
                    means.push_back(r.stats.mean);
                    lats.push_back(r.stats.p99);
                }
                const SpreadStats sp = spread(means);
                const SpreadStats p99s = spread(lats);
                out << (first ? "" : ",\n");
                first = false;
                out << "    {\"dataset\": " << jstr(dataset) << ", \"label\": " << jstr(label)
                    << ", \"family\": " << jstr(pt.family) << ", \"knob\": " << pt.knob
                    << ", \"n\": " << n << ", \"index_bytes_per_key\": " << jnum(pt.bytes_per_key)
                    << ", \"window_keys_median\": " << med << ", \"window_keys_p99\": " << p99
                    << ", \"window_lines_median\": " << jnum(med_lines)
                    << ", \"window_lines_model\": " << jnum(pt.window_lines)
                    << ", \"model_lines_model\": " << jnum(pt.model_lines)
                    << ", \"total_lines_model\": " << jnum(pt.total_lines)
                    << ", \"k\": " << k << ", \"mean_ns_median\": " << jnum(sp.median)
                    << ", \"mean_ns_iqr\": " << jnum(sp.iqr) << ", \"p99_ns_median\": "
                    << jnum(p99s.median) << "}";
                std::fprintf(stderr, "%s %-22s k=%-2zu mean %8.2f ns (iqr %.2f) win %zu keys\n",
                             dataset.c_str(), label.c_str(), k, sp.median, sp.iqr, med);
            }
        };

        for (std::size_t eps : eps_list) {
            PGMIndexWrapper ix(eps);
            ix.build(data);
            EpsilonPoint pt = pgm_point(n, ix.actual_epsilon(), ix.index_only_bytes());
            const std::string label = "pgm(eps=" + std::to_string(ix.actual_epsilon()) + ")";
            const PgmSource src(ix, data.data());
            measure_point(label, pt, src);
        }
        for (std::size_t b : bucket_list) {
            TwoStageRMI ix(TwoStageRMI::Params{b, LastMileMode::Binary});
            ix.build(data);
            std::vector<std::size_t> widths;
            for (std::uint64_t q : qs.existing) {
                const TwoStageRMI::Plan p = ix.plan(q);
                widths.push_back(p.hi - p.lo);
            }
            std::sort(widths.begin(), widths.end());
            const std::size_t med = widths.empty() ? 0 : widths[widths.size() / 2];
            EpsilonPoint pt = rmi_point(n, ix.bucket_count(), ix.index_only_bytes(), med, 0);
            {
                const RmiSource src(ix, data.data());
                measure_point("rmi(b=" + std::to_string(ix.bucket_count()) + ")", pt, src);
            }
            RmiRootModel root;
            root.build(ix.buckets(), opt.rmi_root_segments);
            EpsilonPoint ptr = rmi_point(n, ix.bucket_count(),
                                         ix.index_only_bytes() + root.size_bytes(), med,
                                         root.segment_count());
            const RmiRootSource srcr(ix, root, data.data());
            measure_point("rmi(b=" + std::to_string(ix.bucket_count()) + ")+root", ptr, srcr);
        }
    }
    gate.load_after = read_loadavg();
    gate.governor_after = read_governor();
    out << "\n  ],\n  \"oracle_checked\": " << checked
        << ", \"oracle_mismatches\": " << mismatches << "\n}\n";
    std::fprintf(stderr, "b3-sweep: checked=%zu mismatches=%zu -> %s\n", checked, mismatches,
                 opt.out.c_str());
    return mismatches == 0 ? 0 : 4;
}

// ---------------------------------------------------------------------------
// Model-stage attribution
// ---------------------------------------------------------------------------
//
// The phased kernel's phase timers say the model stage costs a flat 137-157
// ns per query at every k. That number decides the whole Track B verdict, so
// it gets its own measurement: stage 1 alone, no window search, in the same
// grouped shape the kernels use. Run it under perf stat and the counters
// (cycles, instructions, loads dispatched, L2 misses, L3 fills, DRAM fills,
// L1 DTLB misses) attribute that cost between dependent segment loads, lines
// touched, translation and ALU interpolation.
//
// The `alu` family is the calibration: one interpolation over a bucket
// descriptor pinned in L1, i.e. the same arithmetic with no dependent memory
// access in it. That is the ALU floor any model stage has to be compared to.
struct ModelProbe {
    std::string family;
    std::size_t k = 1;
    double ns_per_query = 0.0;
    double resolved_fraction = 0.0;
    std::size_t calls = 0;
    std::size_t window_keys_sum = 0;
    std::size_t window_queries = 0;
};

template <class Source>
ModelProbe probe_source(const char* family, const Source& src, const Keys& q, std::size_t k,
                        double ns_per_tick, std::size_t iters) {
    ModelProbe mp;
    mp.family = family;
    mp.k = k;
    std::vector<Stage1Result> s1(k);
    std::size_t resolved = 0;
    std::size_t width_sum = 0;
    std::size_t width_n = 0;
    std::uint64_t ticks = 0;
    for (std::size_t it = 0; it < iters; ++it) {
        std::size_t i = 0;
        while (i < q.size()) {
            const std::size_t g = std::min(k, q.size() - i);
            const std::uint64_t t0 = read_timer_relaxed();
            for (std::size_t l = 0; l < g; ++l) {
                s1[l] = src.stage1(q[i + l]);
            }
            const std::uint64_t t1 = read_timer_relaxed();
            ticks += t1 - t0;
            for (std::size_t l = 0; l < g; ++l) {
                if (s1[l].resolved) {
                    ++resolved;
                } else {
                    width_sum += s1[l].hi - s1[l].lo;
                    ++width_n;
                }
                sink(s1[l].lo + s1[l].hi + s1[l].pos);
            }
            i += g;
        }
    }
    const double nq = static_cast<double>(q.size() * iters);
    mp.ns_per_query = nq > 0.0 ? static_cast<double>(ticks) * ns_per_tick / nq : 0.0;
    mp.resolved_fraction = nq > 0.0 ? static_cast<double>(resolved) / nq : 0.0;
    mp.calls = static_cast<std::size_t>(nq);
    mp.window_keys_sum = width_sum;
    mp.window_queries = width_n;
    return mp;
}

// One RMI interpolation over a pinned bucket descriptor: the ALU floor.
inline ModelProbe probe_alu_interpolation(const Context& ctx, const Keys& q, std::size_t k,
                                          double ns_per_tick, std::size_t iters) {
    ModelProbe mp;
    mp.family = "alu";
    mp.k = k;
    if (!ctx.have_rmi || ctx.rmi->buckets().empty()) {
        return mp;
    }
    const TwoStageRMI::BucketInfo& bucket = ctx.rmi->buckets()[ctx.rmi->buckets().size() / 2];
    std::uint64_t ticks = 0;
    std::int64_t acc = 0;
    for (std::size_t it = 0; it < iters; ++it) {
        std::size_t i = 0;
        while (i < q.size()) {
            const std::size_t g = std::min(k, q.size() - i);
            const std::uint64_t t0 = read_timer_relaxed();
            for (std::size_t l = 0; l < g; ++l) {
                acc += ctx.rmi->predict_position(bucket, q[i + l]);
            }
            const std::uint64_t t1 = read_timer_relaxed();
            ticks += t1 - t0;
            i += g;
        }
    }
    const double nq = static_cast<double>(q.size() * iters);
    mp.ns_per_query = nq > 0.0 ? static_cast<double>(ticks) * ns_per_tick / nq : 0.0;
    mp.calls = static_cast<std::size_t>(nq);
    if (acc == 42) {
        sink(1);
    }
    return mp;
}

int run_model_probe(const Options& opt) {
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    Gate gate;
    gate.governor_before = read_governor();
    gate.epp_before = read_epp();
    gate.freq_before = read_freqs();
    gate.load_before = read_loadavg();
    gate.competitors_before = snapshot_competitors();
    Metadata md = base_metadata(opt, calib, "model-probe");
    const std::size_t iters = std::max<std::size_t>(1, opt.perf_iters);
    std::vector<ModelProbe> out;
    for (const std::string& file : opt.files) {
        Keys loaded = load_prefix(file, opt.n_limit);
        sort_and_dedup(loaded);
        const std::string dataset = std::filesystem::path(file).stem().string();
        md.dataset = dataset;
        md.n = loaded.size();
        // Build directly: model-probe names families (pgm, rmi, rmiroot, alu),
        // not kernel ids, so the sweep's family filter does not apply.
        Context ctx;
        ctx.data = std::move(loaded);
        const std::vector<std::string> fams = split_csv(opt.kernels_csv);
        const bool want_pgm = std::find(fams.begin(), fams.end(), "pgm") != fams.end();
        const bool want_rmi = std::find(fams.begin(), fams.end(), "rmi") != fams.end() ||
                              std::find(fams.begin(), fams.end(), "rmiroot") != fams.end() ||
                              std::find(fams.begin(), fams.end(), "alu") != fams.end();
        const bool want_root = std::find(fams.begin(), fams.end(), "rmiroot") != fams.end();
        if (want_pgm) {
            ctx.pgm = std::make_unique<PGMIndexWrapper>(opt.pgm_eps);
            ctx.pgm->build(ctx.data);
            ctx.have_pgm = true;
        }
        if (want_rmi) {
            ctx.rmi = std::make_unique<TwoStageRMI>(
                TwoStageRMI::Params{opt.rmi_buckets, LastMileMode::Binary});
            ctx.rmi->build(ctx.data);
            ctx.have_rmi = true;
        }
        if (want_root) {
            ctx.root.build(ctx.rmi->buckets(), opt.rmi_root_segments);
            ctx.have_root = true;
        }
        fill_space(md, ctx);
        const QuerySets qs = generate_queries(ctx.data, opt.queries, opt.seed);
        for (const std::string& fam : split_csv(opt.kernels_csv)) {
            for (std::size_t k : opt.ks) {
                ModelProbe mp;
                if (fam == "pgm") {
                    const PgmSource src(*ctx.pgm, ctx.keys());
                    mp = probe_source("pgm", src, qs.existing, k, calib.ns_per_tick, iters);
                } else if (fam == "rmi") {
                    const RmiSource src(*ctx.rmi, ctx.keys());
                    mp = probe_source("rmi", src, qs.existing, k, calib.ns_per_tick, iters);
                } else if (fam == "rmiroot") {
                    const RmiRootSource src(*ctx.rmi, ctx.root, ctx.keys());
                    mp = probe_source("rmiroot", src, qs.existing, k, calib.ns_per_tick, iters);
                } else if (fam == "alu") {
                    mp = probe_alu_interpolation(ctx, qs.existing, k, calib.ns_per_tick, iters);
                } else {
                    throw std::runtime_error("model-probe family: pgm | rmi | rmiroot | alu");
                }
                mp.family = fam;
                out.push_back(mp);
                std::fprintf(stderr, "model-probe %s %-8s k=%-2zu %8.2f ns/query resolved %.3f\n",
                             dataset.c_str(), fam.c_str(), k, mp.ns_per_query,
                             mp.resolved_fraction);
            }
        }
    }
    if (!opt.perf_json_out.empty()) {
        ensure_parent_dir(opt.perf_json_out);
        std::ofstream js(opt.perf_json_out);
        js << "{\"dataset\": " << jstr(md.dataset) << ", \"n\": " << md.n
           << ", \"iters\": " << iters << ", \"probes\": [";
        for (std::size_t i = 0; i < out.size(); ++i) {
            js << (i ? ", " : "") << "{\"family\": " << jstr(out[i].family)
               << ", \"k\": " << out[i].k
               << ", \"ns_per_query\": " << jnum(out[i].ns_per_query)
               << ", \"resolved_fraction\": " << jnum(out[i].resolved_fraction)
               << ", \"window_keys_mean\": "
               << jnum(out[i].window_queries == 0
                           ? 0.0
                           : static_cast<double>(out[i].window_keys_sum) /
                                 static_cast<double>(out[i].window_queries))
               << "}";
        }
        js << "]}\n";
    }
    ensure_parent_dir(opt.out);
    std::ofstream out_json(opt.out);
    out_json << "{\n  \"schema\": \"epsdelta.frontier.kernels.modelprobe/1\",\n";
    out_json << "  \"metadata\": {\"git_sha\": " << jstr(git_field("HEAD"))
             << ", \"git_branch\": " << jstr(git_field("--abbrev-ref HEAD"))
             << ", \"timestamp\": " << jstr(iso_now()) << ", \"hostname\": " << jstr(read_hostname())
             << ", \"nproc\": " << sysconf(_SC_NPROCESSORS_ONLN)
             << ", \"dataset\": " << jstr(md.dataset) << ", \"n\": " << md.n
             << ", \"queries\": " << opt.queries << ", \"iters\": " << iters
             << ", \"seed\": " << opt.seed << ", \"loadavg_before\": " << jstr(gate.load_before.raw)
             << ", \"governor_before\": " << jstr(gate.governor_before)
             << ", \"epp_before\": " << jstr(gate.epp_before)
             << ", \"tsc_ghz\": " << jnum(calib.tsc_ghz)
             << ", \"pinned_cpu\": " << opt.pin_core
             << ", \"index_bytes_per_key\": [";
    for (std::size_t i = 0; i < md.space.size(); ++i) {
        out_json << (i ? ", " : "") << "{\"label\": " << jstr(md.space[i].first)
                 << ", \"index_bytes_per_key\": " << jnum(md.space[i].second) << "}";
    }
    out_json << "]},\n  \"probes\": [\n";
    for (std::size_t i = 0; i < out.size(); ++i) {
        out_json << "    {\"dataset\": " << jstr(md.dataset) << ", \"family\": "
                 << jstr(out[i].family) << ", \"k\": " << out[i].k
                 << ", \"ns_per_query\": " << jnum(out[i].ns_per_query)
                 << ", \"resolved_fraction\": " << jnum(out[i].resolved_fraction)
                 << ", \"window_keys_mean\": "
                 << jnum(out[i].window_queries == 0
                             ? 0.0
                             : static_cast<double>(out[i].window_keys_sum) /
                                   static_cast<double>(out[i].window_queries))
                 << "}" << (i + 1 < out.size() ? ",\n" : "\n");
    }
    out_json << "  ]\n}\n";
    std::fprintf(stderr, "model-probe: %zu probes -> %s\n", out.size(), opt.out.c_str());
    return 0;
}

// ---------------------------------------------------------------------------
// Hardware counters: perf stat around an inner run of this same binary
// ---------------------------------------------------------------------------
// Five events per group is the hard limit on this PMU (a sixth silently
// zeroes the group), and none of the Intel LLC events exist here, so the
// attribution needs two groups: `core` for IPC and MAB allocations, `mem` for
// where the fills actually come from and for translation.
struct PerfGroup {
    const char* name;
    const char* events;
};
// Three events per group, not five: with five the counter set saturates the
// PMU and perf silently drops individual events, which shows up as
// "unavailable" rows instead of numbers. Three always count.
const PerfGroup kPerfGroups[] = {
    {"core", "cycles:u,instructions,ls_mab_alloc.all_allocations"},
    {"mem", "cycles:u,ls_dmnd_fills_from_sys.mem_io_local,ls_l1_d_tlb_miss.all"},
};

void parse_perf_output(const std::string& text,
                       std::vector<std::pair<std::string, std::string>>* out) {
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
    if (opt.model_probe) {
        return run_model_probe(opt);
    }
    const TimerCalib calib = calibrate_timer();
    if (opt.pin_core >= 0) {
        pin_to_core(opt.pin_core);
    }
    if (opt.files.empty()) {
        return 2;
    }
    const std::string file = opt.files.front();
    const std::string dataset = std::filesystem::path(file).stem().string();
    Keys data = load_prefix(file, opt.n_limit);
    sort_and_dedup(data);
    Context ctx = build_context(opt, std::move(data));
    const QuerySets qs = generate_queries(ctx.data, opt.queries, opt.seed);
    const std::vector<std::size_t> expected = oracle_positions(ctx.data, qs.existing);
    const std::string id = split_csv(opt.kernels_csv).front();
    const std::size_t k = opt.ks.front();
    // Warm once, then the measured loop opt.perf_iters times.
    (void)run_kernel(id, ctx, qs.existing, expected, k, calib.ns_per_tick);
    RunResult acc;
    std::size_t iters = 0;
    for (std::size_t it = 0; it < opt.perf_iters; ++it) {
        RunResult one = run_kernel(id, ctx, qs.existing, expected, k, calib.ns_per_tick);
        acc.stats.mean += one.stats.mean;
        acc.stats.p50 += one.stats.p50;
        acc.stats.p99 += one.stats.p99;
        acc.wall_ns += one.wall_ns;
        acc.throughput += one.throughput;
        acc.counters.prefetches += one.counters.prefetches;
        acc.counters.fallbacks += one.counters.fallbacks;
        acc.mismatches += one.mismatches;
        acc.checked += one.checked;
        ++iters;
    }
    if (iters > 0) {
        const double inv = 1.0 / static_cast<double>(iters);
        acc.stats.mean *= inv;
        acc.stats.p50 *= inv;
        acc.stats.p99 *= inv;
        acc.throughput *= inv;
    }
    if (!opt.perf_json_out.empty()) {
        ensure_parent_dir(opt.perf_json_out);
        std::ofstream out(opt.perf_json_out);
        out << "{\"dataset\": " << jstr(dataset) << ", \"n\": " << ctx.n()
            << ", \"kernel\": " << jstr(id) << ", \"k\": " << k
            << ", \"count\": " << qs.existing.size() << ", \"mean_ns\": " << jnum(acc.stats.mean)
            << ", \"p99_ns\": " << jnum(acc.stats.p99) << ", \"wall_ns\": " << jnum(acc.wall_ns)
            << ", \"throughput_q_per_ns\": " << jnum(acc.throughput)
            << ", \"fallbacks\": " << acc.counters.fallbacks
            << ", \"prefetches\": " << acc.counters.prefetches << ", \"iters\": " << iters
            << ", \"mismatches\": " << acc.mismatches << ", \"checked\": " << acc.checked
            << ", \"tsc_ghz\": " << jnum(calib.tsc_ghz) << "}\n";
    }
    return acc.mismatches == 0 ? 0 : 4;
}

int run_perf(const Options& opt) {
    const std::string self = self_path();
    struct PerfRun {
        std::vector<std::pair<std::string, std::string>> counters;
        std::string inner_json;
        bool ok = false;
    };
    auto run_once = [&](const std::string& file, const std::string& id, std::size_t k,
                        std::size_t iters, const char* events) -> PerfRun {
        PerfRun pr;
        const std::string tmp = std::filesystem::temp_directory_path().string() +
                                "/epsdelta_kernels_inner_" + std::to_string(getpid()) + ".json";
        const std::string pout = std::filesystem::temp_directory_path().string() +
                                 "/epsdelta_kernels_stat_" + std::to_string(getpid()) + ".csv";
        std::string inner = self + " --perf-inner --files " + shell_quote(file) + " --n " +
                            std::to_string(opt.n_limit) + " --kernels " + shell_quote(id) +
                            " --k " + std::to_string(k) + " --queries " +
                            std::to_string(opt.queries) + " --seed " + std::to_string(opt.seed) +
                            " --pgm-eps " + std::to_string(opt.pgm_eps) + " --rmi-buckets " +
                            std::to_string(opt.rmi_buckets) + " --rmi-root-segments " +
                            std::to_string(opt.rmi_root_segments) + " --perf-iters " +
                            std::to_string(iters) + " --perf-json-out " + shell_quote(tmp) +
                            (opt.model_probe ? " --model-probe" : "") + " --out " +
                            shell_quote(tmp + ".receipt.json");
        if (opt.pin_core >= 0) {
            inner = "taskset -c " + std::to_string(opt.pin_core) + " " + inner;
        }
        const std::string cmd = "perf stat -x, -o " + shell_quote(pout) + " -e " +
                                shell_quote(std::string("{") + events + "}") + " -- " + inner +
                                " 2>>/tmp/epsdelta_kernels_perf_stderr.log";
        if (opt.loud) {
            std::fprintf(stderr, "perf-command: %s\n", cmd.c_str());
        }
        std::string console;
        const int rc = run_command(cmd, &console);
        {
            std::ifstream ps(pout);
            if (ps) {
                std::stringstream ss;
                ss << ps.rdbuf();
                parse_perf_output(ss.str(), &pr.counters);
            }
        }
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
        << ", \"git_sha\": " << jstr(git_field("HEAD"))
        << ", \"git_branch\": " << jstr(git_field("--abbrev-ref HEAD"))
        << ", \"governor\": " << jstr(read_governor()) << ", \"epp\": " << jstr(read_epp())
        << ", \"queries\": " << opt.queries << ", \"iters\": " << opt.perf_iters
        << ", \"perf_reps\": " << opt.perf_reps << ", \"n\": " << opt.n_limit
        << ", \"seed\": " << opt.seed << ", \"pinned_cpu\": " << opt.pin_core << "},\n";
    out << "  \"notes\": \"counters_per_iter = (measure - baseline)/iters; the baseline run "
           "loads, builds and warms with perf_iters 0 (no measured loop)\",\n";
    out << "  \"records\": [\n";
    std::size_t count = 0;
    std::size_t failures = 0;
    for (const std::string& file : opt.files) {
        const std::string dataset = std::filesystem::path(file).stem().string();
        for (const std::string& id : split_csv(opt.kernels_csv)) {
            for (std::size_t k : opt.ks) {
              for (const PerfGroup& grp : kPerfGroups) {
                (void)run_once(file, id, k, 0, grp.events); // discard the cold baseline
                std::vector<PerfRun> bases;
                std::vector<PerfRun> meas;
                for (std::size_t pr = 0; pr < opt.perf_reps; ++pr) {
                    bases.push_back(run_once(file, id, k, 0, grp.events));
                    meas.push_back(run_once(file, id, k, opt.perf_iters, grp.events));
                }
                for (const PerfRun& p : bases) {
                    failures += p.ok ? 0 : 1;
                }
                for (const PerfRun& p : meas) {
                    failures += p.ok ? 0 : 1;
                }
                out << (count ? ",\n" : "");
                ++count;
                out << "    {\"dataset\": " << jstr(dataset) << ", \"kernel\": " << jstr(id)
                    << ", \"k\": " << k << ", \"group\": " << jstr(grp.name) << ", \"ok\": " << (bases.front().ok && meas.front().ok ? "true" : "false")
                    << ", \"counters_per_iter\": {";
                bool first = true;
                for (const auto& c : meas.front().counters) {
                    std::vector<double> deltas;
                    for (std::size_t pr = 0; pr < opt.perf_reps; ++pr) {
                        const double b = counter_value(bases[pr], c.first);
                        const double m = counter_value(meas[pr], c.first);
                        if (b >= 0.0 && m >= 0.0 && opt.perf_iters > 0) {
                            deltas.push_back((m - b) / static_cast<double>(opt.perf_iters));
                        }
                    }
                    const double per = deltas.empty() ? -1.0 : spread(deltas).median;
                    out << (first ? "" : ", ");
                    first = false;
                    out << jstr(c.first) << ": "
                        << (per < 0.0 ? std::string("\"unavailable\"") : jnum(per));
                }
                out << "}, \"inner\": "
                    << (meas.front().inner_json.empty() ? std::string("null")
                                                        : meas.front().inner_json)
                    << "}";
                std::fprintf(stderr, "perf %s %s k=%zu %s %s\n", dataset.c_str(), id.c_str(), k,
                             grp.name, (bases.front().ok && meas.front().ok) ? "ok" : "FAIL");
              }
            }
        }
    }
    out << "\n  ]\n}\n";
    std::fprintf(stderr, "perf: %zu records, %zu failures -> %s\n", count, failures,
                 opt.out.c_str());
    return failures == 0 ? 0 : 5;
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto next = [&](const char* flag) -> std::string {
                if (i + 1 >= argc) {
                    throw std::runtime_error(std::string("missing value for ") + flag);
                }
                return std::string(argv[++i]);
            };
            if (a == "--files") {
                opt.files.push_back(next("--files"));
            } else if (a == "--n") {
                opt.n_limit = parse_size(next("--n"), "--n");
            } else if (a == "--kernels") {
                opt.kernels_csv = next("--kernels");
            } else if (a == "--k") {
                opt.ks = parse_ks(next("--k"), "--k");
            } else if (a == "--kinds") {
                opt.kinds = split_csv(next("--kinds"));
            } else if (a == "--queries") {
                opt.queries = parse_size(next("--queries"), "--queries");
            } else if (a == "--verify-queries") {
                opt.verify_queries = parse_size(next("--verify-queries"), "--verify-queries");
            } else if (a == "--reps") {
                opt.reps = parse_size(next("--reps"), "--reps");
            } else if (a == "--warmup") {
                opt.warmup = parse_size(next("--warmup"), "--warmup");
            } else if (a == "--seed") {
                opt.seed = static_cast<std::uint64_t>(parse_size(next("--seed"), "--seed"));
            } else if (a == "--pgm-eps") {
                opt.pgm_eps = parse_size(next("--pgm-eps"), "--pgm-eps");
            } else if (a == "--rmi-buckets") {
                opt.rmi_buckets = parse_size(next("--rmi-buckets"), "--rmi-buckets");
            } else if (a == "--rmi-root-segments") {
                opt.rmi_root_segments = parse_size(next("--rmi-root-segments"), "--rmi-root-segments");
            } else if (a == "--out") {
                opt.out = next("--out");
            } else if (a == "--csv") {
                opt.csv = next("--csv");
            } else if (a == "--tag") {
                opt.tag = next("--tag");
            } else if (a == "--pin-core") {
                opt.pin_core = static_cast<int>(parse_size(next("--pin-core"), "--pin-core"));
            } else if (a == "--max-load") {
                opt.max_load = std::stod(next("--max-load"));
            } else if (a == "--max-competitor-pct") {
                opt.max_competitor_pct = std::stod(next("--max-competitor-pct"));
            } else if (a == "--iqr-max-rel") {
                opt.iqr_max_rel = std::stod(next("--iqr-max-rel"));
            } else if (a == "--space") {
                opt.space = true;
            } else if (a == "--b3-sweep") {
                opt.b3_sweep = true;
            } else if (a == "--verify-only") {
                opt.verify_only = true;
            } else if (a == "--perf") {
                opt.perf = true;
            } else if (a == "--perf-inner") {
                opt.perf_inner = true;
            } else if (a == "--model-probe") {
                opt.model_probe = true;
            } else if (a == "--perf-iters") {
                opt.perf_iters = parse_size(next("--perf-iters"), "--perf-iters");
            } else if (a == "--perf-reps") {
                opt.perf_reps = parse_size(next("--perf-reps"), "--perf-reps");
            } else if (a == "--perf-json-out") {
                opt.perf_json_out = next("--perf-json-out");
            } else if (a == "--list-kernels") {
                opt.list_kernels = true;
            } else if (a == "--loud") {
                opt.loud = true;
            } else if (a == "--quiet") {
                opt.loud = false;
            } else if (a == "-h" || a == "--help") {
                usage();
                return 0;
            } else {
                std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
                usage();
                return 2;
            }
        }
        if (opt.list_kernels) {
            for (std::size_t i = 0; i < kKernelCount; ++i) {
                std::printf("%-20s family=%-10s engine=%-7s last_mile=%s prefetch=%d\n",
                            kKernels[i].id, kKernels[i].family, kKernels[i].engine,
                            kKernels[i].last_mile, kKernels[i].needs_prefetch ? 1 : 0);
            }
            return 0;
        }
        if (opt.space) {
            return run_space(opt);
        }
        if (opt.b3_sweep) {
            return run_b3_sweep(opt);
        }
        if (opt.verify_only) {
            return run_verify_only(opt);
        }
        if (opt.model_probe && !opt.perf) {
            return run_model_probe(opt);
        }
        if (opt.perf_inner) {
            return run_perf_inner(opt);
        }
        if (opt.perf) {
            return run_perf(opt);
        }
        if (opt.files.empty()) {
            usage();
            return 2;
        }
        return run_sweep(opt);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
