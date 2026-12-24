#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <dirent.h>
#include <unistd.h>

namespace epsdelta {
namespace frontier {

// ---------------------------------------------------------------------------
// Timer: lfence+rdtsc on x86, steady_clock elsewhere. The lfence orders the
// timed loads before the timestamp read and the "memory" clobber stops the
// compiler from moving work across it, so one timer pair brackets exactly
// one lookup (or one lane round).
// ---------------------------------------------------------------------------
#if defined(__x86_64__) || defined(__i386__)
inline bool timer_is_tsc() { return true; }
inline std::uint64_t read_timer() {
    std::uint32_t lo, hi;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
}
inline std::uint64_t read_timer_plain() {
    std::uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
}
#else
inline bool timer_is_tsc() { return false; }
inline std::uint64_t read_timer() {
    return static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
}
inline std::uint64_t read_timer_plain() { return read_timer(); }
#endif

struct TimerCalib {
    bool is_tsc = false;
    double tsc_ghz = 0.0;
    double ns_per_tick = 1.0;
};

inline TimerCalib calibrate_timer() {
    TimerCalib c;
    c.is_tsc = timer_is_tsc();
    const auto w0 = std::chrono::steady_clock::now();
    const std::uint64_t t0 = read_timer();
    while (std::chrono::steady_clock::now() - w0 < std::chrono::milliseconds(200)) {
    }
    const std::uint64_t t1 = read_timer();
    const auto w1 = std::chrono::steady_clock::now();
    const double wall_ns = std::chrono::duration<double, std::nano>(w1 - w0).count();
    const double ticks = static_cast<double>(t1 - t0);
    if (ticks <= 0.0 || wall_ns <= 0.0) {
        c.ns_per_tick = 1.0;
        return c;
    }
    c.ns_per_tick = wall_ns / ticks;
    if (c.is_tsc) {
        c.tsc_ghz = 1.0 / c.ns_per_tick;
    }
    return c;
}

// ---------------------------------------------------------------------------
// Host state: load average, cpufreq governor and per-CPU frequencies.
// ---------------------------------------------------------------------------
inline std::string read_text_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        return std::string();
    }
    std::string s;
    std::getline(in, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

struct LoadAvg {
    double one = 0.0;
    double five = 0.0;
    double fifteen = 0.0;
    std::string raw;
};

inline LoadAvg read_loadavg() {
    LoadAvg la;
    la.raw = read_text_file("/proc/loadavg");
    std::istringstream iss(la.raw);
    iss >> la.one >> la.five >> la.fifteen;
    return la;
}

struct FreqInfo {
    std::uint64_t min_khz = 0;
    std::uint64_t max_khz = 0;
    double mean_khz = 0.0;
    std::size_t cpu_count = 0;
};

inline FreqInfo read_freqs() {
    FreqInfo f;
    std::uint64_t sum = 0;
    for (int cpu = 0; cpu < 256; ++cpu) {
        const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                 "/cpufreq/scaling_cur_freq";
        const std::string s = read_text_file(path);
        if (s.empty()) {
            continue;
        }
        const std::uint64_t v = static_cast<std::uint64_t>(std::strtoull(s.c_str(), nullptr, 10));
        if (v == 0) {
            continue;
        }
        if (f.cpu_count == 0 || v < f.min_khz) {
            f.min_khz = v;
        }
        if (v > f.max_khz) {
            f.max_khz = v;
        }
        sum += v;
        ++f.cpu_count;
    }
    if (f.cpu_count > 0) {
        f.mean_khz = static_cast<double>(sum) / static_cast<double>(f.cpu_count);
    }
    return f;
}

inline std::string read_governor() {
    const std::string s = read_text_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
    return s.empty() ? "unknown" : s;
}

inline std::string read_epp() {
    const std::string s =
        read_text_file("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference");
    return s.empty() ? "unknown" : s;
}

inline std::string read_hostname() {
    char buf[256] = {0};
    if (gethostname(buf, sizeof(buf) - 1) != 0) {
        return "unknown";
    }
    return std::string(buf);
}

// Runs a shell command and captures stdout+stderr; returns the exit status
// (-1 when popen failed).
inline int run_command(const std::string& cmd, std::string* output) {
    FILE* p = popen(cmd.c_str(), "r");
    if (p == nullptr) {
        return -1;
    }
    std::string out;
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), p) != nullptr) {
        out += buf;
    }
    if (output != nullptr) {
        *output = out;
    }
    const int status = pclose(p);
    if (status == -1) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

inline std::string git_field(const char* args) {
    std::string out;
    const int rc = run_command(std::string("git rev-parse ") + args + " 2>/dev/null", &out);
    if (rc != 0) {
        return std::string();
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
    }
    return out;
}

// Sets the cpufreq governor (needs passwordless sudo or a writable sysfs
// file). Returns the governor actually observed after the attempt.
inline std::string set_governor(const std::string& target) {
    std::string out;
    (void)run_command("sudo -n cpupower frequency-set -g " + target + " >/dev/null 2>&1", &out);
    if (read_governor() == target) {
        return target;
    }
    // Fallback: write scaling_governor directly on every CPU.
    for (int cpu = 0; cpu < 256; ++cpu) {
        const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                 "/cpufreq/scaling_governor";
        (void)run_command("sudo -n sh -c 'echo " + target + " > " + path + "' 2>/dev/null", &out);
    }
    return read_governor();
}

// ---------------------------------------------------------------------------
// Idle null loop: a fixed dependent pointer chase over an L1-resident cycle.
// Its absolute ns per access is a floor that a quiet host reproduces across
// a window; a drifting floor means the window is noisy even when the 1-min
// load average looks calm.
// ---------------------------------------------------------------------------
inline double idle_null_floor_ns(const TimerCalib& calib, std::size_t accesses = 200000) {
    constexpr std::size_t kElems = 2048; // 16 KiB of uint64: L1 resident
    static std::vector<std::uint32_t> next;
    if (next.empty()) {
        next.resize(kElems);
        // Deterministic single-cycle permutation: i -> (i * 1021 + 7) % kElems
        // with kElems a power of two and 1021 odd, so the stride is coprime.
        for (std::size_t i = 0; i < kElems; ++i) {
            next[i] = static_cast<std::uint32_t>((i * 1021 + 7) & (kElems - 1));
        }
    }
    std::uint64_t idx = 0;
    const std::uint64_t t0 = read_timer();
    for (std::size_t i = 0; i < accesses; ++i) {
        idx = next[idx];
    }
    const std::uint64_t t1 = read_timer();
    if (idx == 0xdeadbeefULL) {
        std::fprintf(stderr, " ");
    }
    return static_cast<double>(t1 - t0) * calib.ns_per_tick / static_cast<double>(accesses);
}

// ---------------------------------------------------------------------------
// Userspace memory probes (used when hardware counters are unavailable and
// as a cross-check when they are).
// ---------------------------------------------------------------------------
struct PointerChasePoint {
    std::size_t bytes = 0;
    double ns_per_access = 0.0;
    std::size_t accesses = 0;
};

// Random-cycle pointer chase over `bytes`: every access depends on the
// previous address, so this measures loaded latency of one dependent load.
inline PointerChasePoint pointer_chase(std::size_t bytes, const TimerCalib& calib,
                                       std::size_t min_accesses = 200000) {
    PointerChasePoint p;
    const std::size_t lines = bytes / 64;
    if (lines < 2) {
        return p;
    }
    p.bytes = lines * 64;
    std::vector<std::uint32_t> order(lines);
    for (std::size_t i = 0; i < lines; ++i) {
        order[i] = static_cast<std::uint32_t>(i);
    }
    // xorshift shuffle (deterministic, no <random> state surprises).
    std::uint64_t x = 0x9e3779b97f4a7c15ULL;
    for (std::size_t i = lines - 1; i > 0; --i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        const std::size_t j = static_cast<std::size_t>(x % (i + 1));
        std::swap(order[i], order[j]);
    }
    char* buf = static_cast<char*>(std::aligned_alloc(64, p.bytes));
    if (buf == nullptr) {
        return p;
    }
    // Link each line to the next: store the next line's offset in bytes.
    for (std::size_t i = 0; i + 1 < lines; ++i) {
        const std::uint64_t nxt = static_cast<std::uint64_t>(order[i + 1]) * 64;
        std::memcpy(buf + static_cast<std::size_t>(order[i]) * 64, &nxt, sizeof(nxt));
    }
    const std::uint64_t first = static_cast<std::uint64_t>(order[0]) * 64;
    std::memcpy(buf + static_cast<std::size_t>(order[lines - 1]) * 64, &first, sizeof(first));

    std::size_t accesses = std::max<std::size_t>(min_accesses, lines * 3);
    // Warm up to fill the levels this footprint can occupy.
    std::uint64_t off = first;
    for (std::size_t i = 0; i < lines; ++i) {
        std::memcpy(&off, buf + off, sizeof(off));
    }
    const std::uint64_t t0 = read_timer();
    for (std::size_t i = 0; i < accesses; ++i) {
        std::memcpy(&off, buf + off, sizeof(off));
    }
    const std::uint64_t t1 = read_timer();
    p.accesses = accesses;
    p.ns_per_access = static_cast<double>(t1 - t0) * calib.ns_per_tick /
                      static_cast<double>(accesses);
    std::free(buf);
    if (off == 0xdeadbeefULL) {
        std::fprintf(stderr, " ");
    }
    return p;
}

// Sequential streaming read bandwidth and per-byte cost at a given
// footprint; used with pointer_chase to separate bandwidth from latency.
struct StreamPoint {
    std::size_t bytes = 0;
    double ns_per_byte = 0.0;
};

inline StreamPoint stream_read(std::size_t bytes, const TimerCalib& calib) {
    StreamPoint s;
    if (bytes < 4096) {
        return s;
    }
    std::vector<std::uint64_t> buf(bytes / sizeof(std::uint64_t), 1);
    std::uint64_t sum = 0;
    const std::uint64_t t0 = read_timer();
    for (std::size_t i = 0; i < buf.size(); i += 8) {
        sum += buf[i];
    }
    const std::uint64_t t1 = read_timer();
    s.bytes = bytes;
    s.ns_per_byte = static_cast<double>(t1 - t0) * calib.ns_per_tick /
                    static_cast<double>(bytes);
    if (sum == 0xdeadbeefULL) {
        std::fprintf(stderr, " ");
    }
    return s;
}

} // namespace frontier
} // namespace epsdelta
