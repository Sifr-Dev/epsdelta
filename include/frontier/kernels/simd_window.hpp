#pragma once

// Execution-layer kernel, variant B1: branchless last mile over a bounded, sorted window.
//
// A learned index narrows the answer to a window [lo, hi) whose width is
// 2*epsilon+1 at most. The classic last mile runs std::lower_bound inside
// that window: log2(window) *dependent* probes, each one a load whose
// address depends on the previous comparison. This header replaces that
// dependent chain with a straight-line scan in 4- or 8-key blocks:
//
//   broadcast the query, xor with the sign bit (AVX2 has only signed 64-bit
//   compares), compare four keys at a time, turn the result into a 4-bit
//   mask with movemask_pd, and add popcount(mask) to the running rank. The
//   first block that is not "all four below the key" ends the scan, because
//   the window is sorted: everything after it is >= key.
//
// All loads of a block are independent of each other and of the previous
// block's result, so the core issues them back to back; the only
// serialisation is the loop-carried `total` increment. That is what makes
// the last mile a *memory* problem (how many lines does the window span?)
// instead of a *latency* problem (how many dependent round trips?), and it
// is why B3 chooses epsilon to bound the line count.
//
// Exactness: the kernels only ever count "how many elements of the window
// are below the key", which for a sorted run is exactly
// std::lower_bound(keys+lo, keys+hi, key) - (keys+lo), duplicates included
// and including windows that touch either end of the array. Keys below the
// first key give 0, keys above the last give the window length. The caller
// still runs the neighbour verification the model wrappers run, so a window
// that does not contain the true lower_bound falls back exactly as the
// wrapper does (see kernels/window_sources.hpp).

#include <cstddef>
#include <cstdint>

#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace epsdelta {
namespace frontier {
namespace kernels {

// Scalar reference / fallback: count of keys[p] < key for p in [lo, hi).
// Linear inside the window on purpose; it is only used by the self-test and
// by builds without AVX2.
inline std::size_t window_rank_scalar(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                      std::uint64_t key) noexcept {
    std::size_t total = 0;
    std::size_t p = lo;
    while (p < hi && keys[p] < key) {
        ++total;
        ++p;
    }
    return total;
}

#if defined(__AVX2__)

// Sign-bit flip: converts the unsigned 64-bit compare into AVX2's signed
// cmpgt, which is exact for the full uint64 range.
inline __m256i simd_sign_flip(__m256i v) noexcept {
    return _mm256_xor_si256(v, _mm256_set1_epi64x(static_cast<long long>(0x8000000000000000ULL)));
}

// Early-exit rank: the expected cost is half the window for a uniformly
// distributed error, and one cache line when the model is accurate (the
// common case for the interior of a well-fitted segment).
inline std::size_t window_rank_avx2(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                    std::uint64_t key) noexcept {
    const __m256i kx = simd_sign_flip(_mm256_set1_epi64x(static_cast<long long>(key)));
    std::size_t total = 0;
    std::size_t p = lo;
    while (p + 4 <= hi) {
        const __m256i v = simd_sign_flip(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(keys + p)));
        const __m256i below = _mm256_cmpgt_epi64(kx, v); // kx > v[i]  <=>  keys[p+i] < key
        const unsigned mask =
            static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(below)));
        const unsigned c = static_cast<unsigned>(__builtin_popcount(mask));
        total += c;
        if (c != 4) {
            return total; // this block holds a key >= key, and the run is sorted
        }
        p += 4;
    }
    while (p < hi && keys[p] < key) {
        ++total;
        ++p;
    }
    return total;
}

// Same rank without the early exit: reads the whole window. Used to measure
// the bandwidth cost of the window itself (the "always pay for every line"
// upper bound that B3's epsilon choice is trading against).
inline std::size_t window_rank_avx2_full(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                         std::uint64_t key) noexcept {
    const __m256i kx = simd_sign_flip(_mm256_set1_epi64x(static_cast<long long>(key)));
    std::size_t total = 0;
    std::size_t p = lo;
    while (p + 4 <= hi) {
        const __m256i v = simd_sign_flip(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(keys + p)));
        const __m256i below = _mm256_cmpgt_epi64(kx, v);
        total += static_cast<std::size_t>(
            __builtin_popcount(static_cast<unsigned>(_mm256_movemask_pd(_mm256_castsi256_pd(below)))));
        p += 4;
    }
    while (p < hi && keys[p] < key) {
        ++total;
        ++p;
    }
    return total;
}

// Cache-line granular rank: eight keys per 64-byte line, so a window of
// whole lines costs one mask per line. Same early exit semantics.
inline std::size_t window_rank_avx2_lines(const std::uint64_t* keys, std::size_t lo,
                                          std::size_t hi, std::uint64_t key) noexcept {
    const __m256i kx = simd_sign_flip(_mm256_set1_epi64x(static_cast<long long>(key)));
    std::size_t total = 0;
    std::size_t p = lo;
    while (p + 8 <= hi) {
        const __m256i a = simd_sign_flip(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(keys + p)));
        const __m256i b = simd_sign_flip(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(keys + p + 4)));
        const unsigned ma = static_cast<unsigned>(
            _mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpgt_epi64(kx, a))));
        const unsigned mb = static_cast<unsigned>(
            _mm256_movemask_pd(_mm256_castsi256_pd(_mm256_cmpgt_epi64(kx, b))));
        const unsigned c = static_cast<unsigned>(__builtin_popcount(ma)) +
                           static_cast<unsigned>(__builtin_popcount(mb));
        total += c;
        if (c != 8) {
            return total;
        }
        p += 8;
    }
    while (p < hi && keys[p] < key) {
        ++total;
        ++p;
    }
    return total;
}

#else // !__AVX2__

inline std::size_t window_rank_avx2(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                    std::uint64_t key) noexcept {
    return window_rank_scalar(keys, lo, hi, key);
}
inline std::size_t window_rank_avx2_full(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                         std::uint64_t key) noexcept {
    return window_rank_scalar(keys, lo, hi, key);
}
inline std::size_t window_rank_avx2_lines(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                                          std::uint64_t key) noexcept {
    return window_rank_scalar(keys, lo, hi, key);
}

#endif // __AVX2__

// Which rank kernel a run uses. `Simd` and `SimdLines` differ only in block
// width; `SimdFull` exists to price the window bandwidth.
enum class RankKernel { Scalar, Simd, SimdLines, SimdFull };

inline const char* rank_kernel_name(RankKernel r) {
    switch (r) {
        case RankKernel::Scalar: return "scalar";
        case RankKernel::Simd: return "avx2";
        case RankKernel::SimdLines: return "avx2-lines";
        case RankKernel::SimdFull: return "avx2-full";
    }
    return "?";
}

template <RankKernel R>
inline std::size_t window_rank(const std::uint64_t* keys, std::size_t lo, std::size_t hi,
                               std::uint64_t key) noexcept {
    if constexpr (R == RankKernel::Scalar) {
        return window_rank_scalar(keys, lo, hi, key);
    } else if constexpr (R == RankKernel::Simd) {
        return window_rank_avx2(keys, lo, hi, key);
    } else if constexpr (R == RankKernel::SimdLines) {
        return window_rank_avx2_lines(keys, lo, hi, key);
    } else {
        return window_rank_avx2_full(keys, lo, hi, key);
    }
}

} // namespace kernels
} // namespace frontier
} // namespace epsdelta
