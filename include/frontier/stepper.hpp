#pragma once

// Explicit k-way state machines for the MLP study.
//
// Each stepper answers lower_bound(key) for one lane of an interleaved batch
// by exposing its own algorithm state and doing exactly *one* dependent
// memory probe per advance() call. That lets a driver advance k lanes
// round-robin, so the number of memory requests in flight is controlled by
// the driver and not by the out-of-order window of the core.
//
// Stepper contract (duck-typed, one instantiation per algorithm):
//   struct State { bool done; std::size_t value; ... };
//   State begin(std::uint64_t key) const;      // stage 1 / setup, may probe
//   bool  advance(State&, std::uint64_t) const;// one probe, true when finished
//   void  prefetch_next(const State&) const;   // prefetch the next probe
//   bool  in_stage1(const State&) const;       // still in stage 1?
//   bool  fell_back(const State&) const;       // used the whole-array rescue
//   static constexpr bool kTwoStage;           // has a meaningful stage 1
//   static constexpr const char* kStage1Granularity;
//
// Every stepper is required to be bit-identical to the matching IIndex; the
// harness verifies that against std::lower_bound on every query before it
// times anything.

#include "frontier/eytzinger.hpp"
#include "index.hpp"
#include "pgm_index_wrapper.hpp"
#include "two_stage_rmi.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace epsdelta {
namespace frontier {

// Plain binary search over the flat sorted array (lo/hi state).
class BinaryStepper {
public:
    struct State {
        std::size_t lo = 0;
        std::size_t hi = 0;
        bool done = false;
        std::size_t value = 0;
    };

    static constexpr bool kTwoStage = false;
    static constexpr const char* kStage1Granularity = "none";

    explicit BinaryStepper(const std::vector<std::uint64_t>& keys)
        : keys_(keys.data()), n_(keys.size()) {}

    State begin(std::uint64_t) const {
        State s{0, n_, false, 0};
        if (s.lo >= s.hi) {
            s.done = true;
        }
        return s;
    }

    bool advance(State& s, std::uint64_t key) const {
        const std::size_t mid = s.lo + (s.hi - s.lo) / 2;
        if (keys_[mid] < key) {
            s.lo = mid + 1;
        } else {
            s.hi = mid;
        }
        if (s.lo >= s.hi) {
            s.done = true;
            s.value = s.lo;
            return true;
        }
        return false;
    }

    void prefetch_next(const State& s) const {
        if (!s.done) {
            __builtin_prefetch(keys_ + s.lo + (s.hi - s.lo) / 2, 0, 1);
        }
    }
    bool in_stage1(const State&) const { return false; }
    bool fell_back(const State&) const { return false; }

private:
    const std::uint64_t* keys_;
    std::size_t n_;
};

// Eytzinger (BFS) tree descent (slot/rank state).
class EytzingerStepper {
public:
    struct State {
        std::size_t k = 1;
        std::size_t lo = 0;
        bool done = false;
        std::size_t value = 0;
    };

    static constexpr bool kTwoStage = false;
    static constexpr const char* kStage1Granularity = "none";

    explicit EytzingerStepper(const EytzingerIndex& ix)
        : layout_(ix.layout_data()), rank_(ix.rank_data()), n_(ix.count()) {}

    State begin(std::uint64_t) const {
        State s{1, 0, false, 0};
        if (n_ == 0) {
            s.done = true;
        }
        return s;
    }

    bool advance(State& s, std::uint64_t key) const {
        if (layout_[s.k] < key) {
            s.lo = static_cast<std::size_t>(rank_[s.k]) + 1;
            s.k = 2 * s.k + 1;
        } else {
            s.k = 2 * s.k;
        }
        if (s.k > n_) {
            s.done = true;
            s.value = s.lo;
            return true;
        }
        return false;
    }

    void prefetch_next(const State& s) const {
        if (!s.done) {
            __builtin_prefetch(layout_ + s.k, 0, 1);
        }
    }
    bool in_stage1(const State&) const { return false; }
    bool fell_back(const State&) const { return false; }

private:
    const std::uint64_t* layout_;
    const std::uint32_t* rank_;
    std::size_t n_;
};

// Shared window phase: bounded binary search inside [lo, hi), then the
// neighbour verification both model wrappers perform, then the whole-array
// rescue when a neighbour check fails.
namespace detail {

enum Phase : std::uint8_t { kBucket = 0, kWindow = 1, kVerifyLeft = 2, kVerifyRight = 3, kFallback = 4 };

struct WindowState {
    std::size_t lo = 0;
    std::size_t hi = 0;
    std::size_t cand = 0;
    std::size_t flo = 0;
    std::size_t fhi = 0;
    std::uint8_t phase = kWindow;
    bool done = false;
    bool used_fallback = false;
    std::size_t value = 0;
};

// One probe of the window/verify/fallback phases. Returns true when the lane
// has finished (state.value holds the answer).
inline bool window_advance(WindowState& s, const std::uint64_t* keys, std::size_t n,
                           std::uint64_t key) {
    switch (s.phase) {
        case kWindow: {
            const std::size_t mid = s.lo + (s.hi - s.lo) / 2;
            if (keys[mid] < key) {
                s.lo = mid + 1;
            } else {
                s.hi = mid;
            }
            if (s.lo >= s.hi) {
                s.cand = s.lo;
                s.phase = kVerifyLeft;
            }
            return false;
        }
        case kVerifyLeft:
            if (s.cand == 0 || keys[s.cand - 1] < key) {
                s.phase = kVerifyRight;
            } else {
                s.phase = kFallback;
                s.used_fallback = true;
                s.flo = 0;
                s.fhi = n;
            }
            return false;
        case kVerifyRight:
            if (s.cand == n || keys[s.cand] >= key) {
                s.value = s.cand;
                s.done = true;
                return true;
            }
            s.phase = kFallback;
            s.used_fallback = true;
            s.flo = 0;
            s.fhi = n;
            return false;
        case kFallback: {
            const std::size_t mid = s.flo + (s.fhi - s.flo) / 2;
            if (keys[mid] < key) {
                s.flo = mid + 1;
            } else {
                s.fhi = mid;
            }
            if (s.flo >= s.fhi) {
                s.value = s.flo;
                s.done = true;
                return true;
            }
            return false;
        }
        default:
            s.done = true;
            return true;
    }
}

inline void window_prefetch(const WindowState& s, const std::uint64_t* keys, std::size_t n) {
    if (s.done) {
        return;
    }
    switch (s.phase) {
        case kWindow:
            if (s.lo < s.hi) {
                __builtin_prefetch(keys + s.lo + (s.hi - s.lo) / 2, 0, 1);
            }
            break;
        case kVerifyLeft:
            if (s.cand > 0) {
                __builtin_prefetch(keys + s.cand - 1, 0, 1);
            }
            break;
        case kVerifyRight:
            if (s.cand < n) {
                __builtin_prefetch(keys + s.cand, 0, 1);
            }
            break;
        case kFallback:
            __builtin_prefetch(keys + s.flo + (s.fhi - s.flo) / 2, 0, 1);
            break;
        default:
            break;
    }
}

} // namespace detail

// Linear last mile inside the RMI window (LastMileMode::Linear): one probe
// per advance, exactly like the wrapper's scan.
class RmiStepper {
public:
    struct State {
        std::size_t blo = 0;
        std::size_t bhi = 0;
        std::size_t bucket = 0;
        std::size_t scan = 0;
        detail::WindowState w;
        std::uint8_t phase = detail::kBucket;
        bool done = false;
        std::size_t value = 0;
    };

    static constexpr bool kTwoStage = true;
    static constexpr const char* kStage1Granularity = "stepwise_bucket_search";

    explicit RmiStepper(const TwoStageRMI& rmi)
        : rmi_(rmi), keys_(rmi.data().data()), n_(rmi.data().size()), linear_(rmi.params().mode ==
                                                                          LastMileMode::Linear) {}

    State begin(std::uint64_t) const {
        State s;
        s.blo = 0;
        s.bhi = rmi_.buckets().size();
        if (n_ == 0 || s.bhi == 0) {
            s.done = true;
            s.phase = detail::kFallback; // unused
        }
        return s;
    }

    bool advance(State& s, std::uint64_t key) const {
        if (s.phase == detail::kBucket) {
            const std::size_t mid = s.blo + (s.bhi - s.blo) / 2;
            if (rmi_.buckets()[mid].first_key <= key) {
                s.blo = mid + 1;
            } else {
                s.bhi = mid;
            }
            if (s.blo < s.bhi) {
                return false;
            }
            s.bucket = s.blo == 0 ? 0 : s.blo - 1;
            const auto& bucket = rmi_.buckets()[s.bucket];
            const std::int64_t pred = rmi_.predict_position(bucket, key);
            rmi_.window_bounds(bucket, pred, s.w.lo, s.w.hi);
            if (linear_) {
                s.scan = s.w.lo;
            }
            s.phase = detail::kWindow;
            s.w.phase = detail::kWindow;
            if (!linear_ && s.w.lo >= s.w.hi) {
                // Empty window: the wrapper falls straight through to the
                // neighbour checks, so do the same (no probe to issue).
                s.w.cand = s.w.lo;
                s.w.phase = detail::kVerifyLeft;
                s.phase = detail::kVerifyLeft;
            }
            return false;
        }
        if (linear_ && s.phase == detail::kWindow) {
            if (s.scan < s.w.hi && keys_[s.scan] < key) {
                ++s.scan;
                return false;
            }
            s.w.cand = s.scan;
            s.w.phase = detail::kVerifyLeft;
            s.phase = detail::kVerifyLeft;
            return false;
        }
        const bool done = detail::window_advance(s.w, keys_, n_, key);
        s.phase = s.w.phase;
        s.done = done;
        s.value = s.w.value;
        return done;
    }

    void prefetch_next(const State& s) const {
        if (s.done) {
            return;
        }
        if (s.phase == detail::kBucket) {
            __builtin_prefetch(&rmi_.buckets()[s.blo + (s.bhi - s.blo) / 2].first_key, 0, 1);
            return;
        }
        if (linear_ && s.phase == detail::kWindow) {
            if (s.scan < s.w.hi) {
                __builtin_prefetch(keys_ + s.scan, 0, 1);
            }
            return;
        }
        detail::window_prefetch(s.w, keys_, n_);
    }
    bool in_stage1(const State& s) const { return s.phase == detail::kBucket; }
    bool fell_back(const State& s) const { return s.w.used_fallback; }

private:
    const TwoStageRMI& rmi_;
    const std::uint64_t* keys_;
    std::size_t n_;
    bool linear_;
};

// PGM model stage is a single opaque call in the wrapper (multi-level
// segment search inside pgm::PGMIndex::search), so stage 1 is atomic here;
// stage 2 (the bounded window) is fully stepwise and interleavable.
class PgmStepper {
public:
    struct State {
        detail::WindowState w;
        std::uint8_t phase = detail::kWindow;
        bool done = false;
        std::size_t value = 0;
    };

    static constexpr bool kTwoStage = true;
    static constexpr const char* kStage1Granularity = "opaque_call";

    explicit PgmStepper(const PGMIndexWrapper& pgm) : pgm_(pgm), keys_(pgm.data().data()),
                                                      n_(pgm.data().size()) {}

    State begin(std::uint64_t key) const {
        State s;
        const PGMIndexWrapper::Window w = pgm_.window(key);
        if (w.resolved) {
            s.done = true;
            s.value = w.pos;
            return s;
        }
        s.w.lo = w.lo;
        s.w.hi = w.hi;
        s.w.phase = detail::kWindow;
        s.phase = detail::kWindow;
        if (s.w.lo >= s.w.hi) {
            s.w.cand = s.w.lo;
            s.w.phase = detail::kVerifyLeft;
            s.phase = detail::kVerifyLeft;
        }
        return s;
    }

    bool advance(State& s, std::uint64_t key) const {
        const bool done = detail::window_advance(s.w, keys_, n_, key);
        s.done = done;
        s.value = s.w.value;
        return done;
    }

    void prefetch_next(const State& s) const { detail::window_prefetch(s.w, keys_, n_); }
    bool in_stage1(const State&) const { return false; }
    bool fell_back(const State& s) const { return s.w.used_fallback; }

private:
    const PGMIndexWrapper& pgm_;
    const std::uint64_t* keys_;
    std::size_t n_;
};

} // namespace frontier
} // namespace epsdelta
