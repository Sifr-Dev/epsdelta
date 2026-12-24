#pragma once

// Track B, variant B2: execution-layer kernels over a learned index.
//
// Three engines, all exact lower_bound:
//
//   Plain   : one query at a time, last mile = B1 SIMD rank. This is the
//             paper's batch protocol with a branchless last mile.
//   Kway    : k-lane round-robin state machine, one dependent memory probe
//             per lane per turn, optional prefetch of each lane's next probe.
//             This is the inherited harness's serialized/pipelined shape and
//             is what a "learned index under MLP" looks like without any
//             co-design (the last mile stays a dependent binary search).
//   Phased  : B2 proper. For a group of k lanes: (1) every lane's stage 1,
//             (2) prefetch every cache line of every lane's stage-2 window,
//             deduplicated, (3) every lane's SIMD last mile. All window loads
//             are then issued while the model stage of later lanes is still
//             running, so the window fetch overlaps instead of following the
//             model call.
//
// Phase timers accumulate per phase so "model-eval bound" versus "memory
// bound" is measured directly rather than inferred: model_ns is what stage 1
// costs with the rest of the group's work in flight, lastmile_ns is what the
// window costs once its lines are in flight.

#include "frontier/host_probe.hpp"
#include "frontier/kernels/simd_window.hpp"
#include "frontier/kernels/window_sources.hpp"
#include "frontier/stepper.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace epsdelta {
namespace frontier {
namespace kernels {

// ---------------------------------------------------------------------------
// Counters and phase accounting
// ---------------------------------------------------------------------------
struct KernelCounters {
    std::size_t fallbacks = 0;    // lanes rescued by the whole-array search
    std::size_t model_calls = 0;  // stage-1 invocations
    std::size_t rank_blocks = 0;  // SIMD blocks read by the last mile
    std::size_t prefetches = 0;   // line prefetches issued
    std::size_t dedup_hits = 0;   // discarded duplicate line prefetches
    std::size_t window_lines = 0; // lines a lane's window spans (summed)
    double model_ns = 0.0;        // phase 1, summed over groups
    double prefetch_ns = 0.0;     // phase 2
    double lastmile_ns = 0.0;     // phase 3
};

// Relaxed timestamp: rdtsc without the lfence. Inside a batched kernel the
// lfence is not just useless, it is destructive: it drains the load pipe, so
// one mark per lane serializes every lane's memory chain and turns an
// overlapped phase into a queue. Marks and phase boundaries therefore use the
// relaxed read; only the whole-run wall clock and the k=1 per-query bracket
// keep lfence+rdtsc (that bracket is what makes a single lookup's latency
// well defined).
inline std::uint64_t read_timer_relaxed() {
#if defined(__x86_64__) || defined(__i386__)
    return __rdtsc();
#else
    return read_timer();
#endif
}

// Lane timer: one mark pair per lane. `precise` keeps the lfence for k == 1
// (a single lane, nothing to overlap); k > 1 uses the relaxed read.
class LaneTimer {
public:
    LaneTimer(std::size_t cap, double ns_per_tick, bool precise = true)
        : t0_(cap, 0), ns_(ns_per_tick), precise_(precise) {
        lat_.reserve(cap);
    }
    void start(std::size_t lane) { t0_[lane] = precise_ ? read_timer() : read_timer_relaxed(); }
    void stop(std::size_t lane) {
        const std::uint64_t t1 = precise_ ? read_timer() : read_timer_relaxed();
        lat_.push_back(static_cast<double>(t1 - t0_[lane]) * ns_);
    }
    std::vector<double>& samples() { return lat_; }
    const std::vector<double>& samples() const { return lat_; }

private:
    std::vector<std::uint64_t> t0_;
    double ns_;
    bool precise_;
    std::vector<double> lat_;
};

// ---------------------------------------------------------------------------
// KernelStepper: a source-driven window state machine
// ---------------------------------------------------------------------------
//
// Duck-type compatible with the inherited steppers (begin/advance/
// prefetch_next/in_stage1/fell_back), so the inherited k-way engine shape can
// drive any source: PGM, RMI, RMI+root. Stage 1 is atomic (one call) and the
// window phase is exactly detail::window_advance, the phase machine the
// inherited PgmStepper and RmiStepper already use. With PgmSource this
// stepper is therefore the same algorithm as PgmStepper, which the self-test
// checks lane by lane.
template <class Source>
class KernelStepper {
public:
    struct State {
        detail::WindowState w;
        bool done = false;
        std::size_t value = 0;
    };

    static constexpr bool kTwoStage = true;
    static constexpr const char* kStage1Granularity = "atomic_source_call";

    KernelStepper(const Source& src, const std::uint64_t* keys, std::size_t n)
        : src_(src), keys_(keys), n_(n) {}

    State begin(std::uint64_t key) const {
        State s;
        const Stage1Result r = src_.stage1(key);
        if (r.resolved) {
            s.done = true;
            s.value = r.pos;
            return s;
        }
        s.w.lo = r.lo;
        s.w.hi = r.hi;
        s.w.phase = detail::kWindow;
        if (s.w.lo >= s.w.hi) {
            s.w.cand = s.w.lo;
            s.w.phase = detail::kVerifyLeft;
        }
        return s;
    }

    bool advance(State& s, std::uint64_t key) const {
        const bool done = detail::window_advance(s.w, keys_, n_, key);
        s.done = done;
        s.value = s.w.value;
        return done;
    }

    void prefetch_next(const State& s) const {
        if (!s.done) {
            detail::window_prefetch(s.w, keys_, n_);
        }
    }
    bool in_stage1(const State&) const { return false; }
    bool fell_back(const State& s) const { return s.w.used_fallback; }
    std::size_t value_of(const State& s) const { return s.value; }

private:
    Source src_;
    const std::uint64_t* keys_;
    std::size_t n_;
};

// ---------------------------------------------------------------------------
// Plain engine: one query at a time, SIMD last mile
// ---------------------------------------------------------------------------
//
// For every query: stage 1 gives [lo, hi); the SIMD rank gives the offset of
// the answer inside it; the neighbour check decides whether the window's
// proof held. No prefetch is issued: in the plain engine the window load is
// the only thing to overlap, and the out-of-order window of the core does
// that for the few blocks a typical window needs.
template <class Source, RankKernel R>
inline std::size_t simd_lookup_one(const Source& src, const std::uint64_t* keys, std::size_t n,
                                   std::uint64_t key, KernelCounters* c) noexcept {
    const Stage1Result r = src.stage1(key);
    ++c->model_calls;
    if (r.resolved) {
        return r.pos;
    }
    const std::size_t cand = r.lo + window_rank<R>(keys, r.lo, r.hi, key);
    c->rank_blocks += (r.hi - r.lo + 3) / 4;
    c->window_lines += LinePrefetcher::window_lines(r.lo, r.hi);
    bool fb = false;
    const std::size_t v = verify_or_full(keys, n, cand, key, &fb);
    if (fb) {
        ++c->fallbacks;
    }
    return v;
}

// ---------------------------------------------------------------------------
// Phased engine: group prefetch + SIMD last mile (B2 proper)
// ---------------------------------------------------------------------------
//
// `kGroup` lanes at a time. Lanes whose stage 1 resolved are carried straight
// to the answer. Everything else gets its window lines prefetched before any
// lane's window is read.
template <class Source, RankKernel R, bool kPrefetch>
struct PhasedKernel {
    const Source& src;
    const std::uint64_t* keys;
    std::size_t n;
    double ns_of_tick = 1.0;

    // Runs the whole query array in groups of k lanes.
    void run(const std::uint64_t* q, std::size_t nq, std::size_t k, std::size_t* out,
             KernelCounters* c, LaneTimer* timer) const {
        std::vector<Stage1Result> s1(k);
        std::vector<char> done(k, 0);
        LinePrefetcher pf;
        std::size_t i = 0;
        while (i < nq) {
            const std::size_t g = std::min(k, nq - i);
            pf.reset();
            // Phase 1: stage 1 for every lane.
            const std::uint64_t t_m0 = read_timer_relaxed();
            for (std::size_t l = 0; l < g; ++l) {
                timer->start(l);
                s1[l] = src.stage1(q[i + l]);
                ++c->model_calls;
                done[l] = s1[l].resolved;
            }
            const std::uint64_t t_m1 = read_timer_relaxed();
            // Phase 2: prefetch every line of every unresolved lane's window.
            if constexpr (kPrefetch) {
                for (std::size_t l = 0; l < g; ++l) {
                    if (!done[l]) {
                        pf.prefetch_window(keys, s1[l].lo, s1[l].hi);
                        c->window_lines += LinePrefetcher::window_lines(s1[l].lo, s1[l].hi);
                    }
                }
            }
            const std::uint64_t t_p1 = read_timer_relaxed();
            // Phase 3: SIMD last mile for every lane.
            for (std::size_t l = 0; l < g; ++l) {
                std::size_t v = 0;
                if (done[l]) {
                    v = s1[l].pos;
                } else {
                    const Stage1Result& r = s1[l];
                    const std::size_t cand = r.lo + window_rank<R>(keys, r.lo, r.hi, q[i + l]);
                    c->rank_blocks += (r.hi - r.lo + 3) / 4;
                    bool fb = false;
                    v = verify_or_full(keys, n, cand, q[i + l], &fb);
                    if (fb) {
                        ++c->fallbacks;
                    }
                }
                out[i + l] = v;
                timer->stop(l);
            }
            const std::uint64_t t_e1 = read_timer_relaxed();
            c->model_ns += static_cast<double>(t_m1 - t_m0) * ns_of_tick;
            c->prefetch_ns += static_cast<double>(t_p1 - t_m1) * ns_of_tick;
            c->lastmile_ns += static_cast<double>(t_e1 - t_p1) * ns_of_tick;
            c->prefetches += pf.issued();
            c->dedup_hits += pf.dedup_hits();
            i += g;
        }
    }
};


// ---------------------------------------------------------------------------
// B4: model-stage pipelining
// ---------------------------------------------------------------------------
//
// The attribution (docs/frontier_track_b.md section on the model stage) says
// stage 1 is memory bound: its cost scales with the size of the segment table
// and is flat in k, i.e. it is a dependent load chain that saturates whatever
// concurrency the core offers before the window search even starts. In the
// phased engine that chain sits entirely in front of every window load of its
// group.
//
// The pipelined engine moves the model chain of group r+1 in front of the
// last mile of group r. In program order a model-dependent load and a
// window-dependent load are then available together, so the model's latency
// can be covered by the previous group's last mile instead of queueing ahead
// of it. Nothing about the answers changes: each group is still resolved from
// its own stage-1 result.
template <class Source, RankKernel R, bool kPrefetch>
struct PipelinedKernel {
    const Source& src;
    const std::uint64_t* keys;
    std::size_t n;
    double ns_of_tick = 1.0;

    void run(const std::uint64_t* q, std::size_t nq, std::size_t k, std::size_t* out,
             KernelCounters* c, LaneTimer* timer) const {
        std::vector<Stage1Result> buf[2];
        buf[0].resize(k);
        buf[1].resize(k);
        std::vector<char> resolved(k, 0);
        LinePrefetcher pf;
        if (nq == 0 || k == 0) {
            return;
        }
        const std::size_t groups = (nq + k - 1) / k;
        auto width = [&](std::size_t g) {
            return std::min(k, nq - g * k);
        };
        // Prologue: stage 1 for group 0.
        std::uint64_t t_model = 0;
        {
            const std::size_t g = width(0);
            const std::uint64_t t0 = read_timer_relaxed();
            for (std::size_t l = 0; l < g; ++l) {
                buf[0][l] = src.stage1(q[l]);
                ++c->model_calls;
            }
            t_model = read_timer_relaxed() - t0;
        }
        for (std::size_t r = 0; r < groups; ++r) {
            const std::size_t ga = width(r);
            const std::size_t base = r * k;
            // Issue stage 1 for the next group before touching this one.
            std::uint64_t t_pf = 0;
            std::uint64_t t_lm = 0;
            if (r + 1 < groups) {
                const std::size_t gb = width(r + 1);
                const std::size_t nbase = (r + 1) * k;
                const std::uint64_t t0 = read_timer_relaxed();
                for (std::size_t l = 0; l < gb; ++l) {
                    buf[(r + 1) & 1][l] = src.stage1(q[nbase + l]);
                    ++c->model_calls;
                }
                t_model += read_timer_relaxed() - t0;
            }
            const std::uint64_t t_p0 = read_timer_relaxed();
            if constexpr (kPrefetch) {
                pf.reset();
                for (std::size_t l = 0; l < ga; ++l) {
                    if (!buf[r & 1][l].resolved) {
                        pf.prefetch_window(keys, buf[r & 1][l].lo, buf[r & 1][l].hi);
                        c->window_lines +=
                            LinePrefetcher::window_lines(buf[r & 1][l].lo, buf[r & 1][l].hi);
                    }
                }
            }
            const std::uint64_t t_p1 = read_timer_relaxed();
            for (std::size_t l = 0; l < ga; ++l) {
                timer->start(l);
                const Stage1Result& s1 = buf[r & 1][l];
                std::size_t v = 0;
                if (s1.resolved) {
                    v = s1.pos;
                } else {
                    const std::size_t cand =
                        s1.lo + window_rank<R>(keys, s1.lo, s1.hi, q[base + l]);
                    c->rank_blocks += (s1.hi - s1.lo + 3) / 4;
                    bool fb = false;
                    v = verify_or_full(keys, n, cand, q[base + l], &fb);
                    if (fb) {
                        ++c->fallbacks;
                    }
                }
                out[base + l] = v;
                timer->stop(l);
            }
            t_pf = t_p1 - t_p0;
            t_lm = read_timer_relaxed() - t_p1;
            c->model_ns += static_cast<double>(t_model) * ns_of_tick;
            c->prefetch_ns += static_cast<double>(t_pf) * ns_of_tick;
            c->lastmile_ns += static_cast<double>(t_lm) * ns_of_tick;
            c->prefetches += pf.issued();
            c->dedup_hits += pf.dedup_hits();
            t_model = 0;
        }
    }
};

// ---------------------------------------------------------------------------
// Phased engine without prefetch: the control that isolates the prefetch
// ---------------------------------------------------------------------------
// Same three phases, but phase 2 is a no-op, so the SIMD last mile still
// runs grouped but its window lines are demand-loaded. The difference to the
// prefetching version is the prefetch's contribution on this host.

// ---------------------------------------------------------------------------
// K-way engine (mirrors the inherited harness's serialized / pipelined shape)
// ---------------------------------------------------------------------------
//
// `Stepper` is any of the inherited steppers or KernelStepper<Source>.
template <class Stepper>
inline void run_kway(const Stepper& st, bool pipelined, std::size_t k, const std::uint64_t* q,
                     std::size_t nq, std::size_t* out, KernelCounters* c, LaneTimer* timer,
                     std::size_t* probes) {
    std::vector<typename Stepper::State> states(k);
    std::vector<char> active(k, 0);
    std::size_t i = 0;
    while (i < nq) {
        const std::size_t g = std::min(k, nq - i);
        std::size_t live = 0;
        for (std::size_t l = 0; l < g; ++l) {
            timer->start(l);
            states[l] = st.begin(q[i + l]);
            ++c->model_calls;
            if (pipelined && !states[l].done) {
                st.prefetch_next(states[l]);
            }
            if (states[l].done) {
                out[i + l] = static_cast<std::size_t>(states[l].value);
                if (st.fell_back(states[l])) {
                    ++c->fallbacks;
                }
                timer->stop(l);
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
                ++(*probes);
                if (done) {
                    out[i + l] = static_cast<std::size_t>(states[l].value);
                    if (st.fell_back(states[l])) {
                        ++c->fallbacks;
                    }
                    timer->stop(l);
                    active[l] = 0;
                    --live;
                } else if (pipelined) {
                    st.prefetch_next(states[l]);
                }
            }
        }
        i += g;
    }
}

} // namespace kernels
} // namespace frontier
} // namespace epsdelta
