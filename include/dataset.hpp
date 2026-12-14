#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace epsdelta {

using Keys = std::vector<std::uint64_t>;

// Load a binary file of native-endian uint64_t keys. Two layouts are
// accepted:
//  - SOSD layout (decompressed SOSD downloads): an 8-byte little-endian
//    uint64 *element-count header* followed by that many keys, so
//    file_size == 8 * (count + 1). The header is detected exactly
//    (first_u64 == total_u64s - 1, with at least 2 u64s in the file) and
//    dropped. Derived subsamples of SOSD files preserve this header.
//  - Pure raw key array (our synthetic/correctness files): no header.
// A pure-raw file whose first key happens to equal (number of u64s - 1)
// would be misdetected as SOSD; that requires first_key == N-1 exactly,
// which sorted unique datasets starting near 0 do not satisfy (and the
// single-key file [0] is excluded by the >= 2 u64s guard).
// Throws std::runtime_error on I/O errors or a size that is not a multiple
// of 8 bytes.
Keys load_binary_u64(const std::string& path);

struct PrepareStats {
    bool was_sorted = true;
    bool was_unique = true;
    std::size_t duplicates_removed = 0;
};

// Sort ascending and remove duplicates in place, reporting what changed.
PrepareStats sort_and_dedup(Keys& keys);

// First min(n_limit, size) keys (0 means "all"); input must already be sorted.
Keys first_n(const Keys& sorted_keys, std::size_t n_limit);

struct QuerySets {
    Keys existing; // sampled from the dataset itself (with replacement)
    Keys missing;  // values guaranteed absent from the dataset
};

// Deterministic (mt19937_64 seeded from `seed`) query generation.
// Requires data sorted (dedup not required). Missing values are drawn from
// gaps between consecutive keys and from just past sampled keys / uniform in
// [min,max]; every candidate is verified absent via binary search, and
// overflow at UINT64_MAX is avoided. For an empty dataset, missing values
// are uniform over the full uint64 range and existing is empty.
QuerySets generate_queries(const Keys& sorted_data, std::size_t per_kind, std::uint64_t seed);

// Built-in sorted-unique synthetic datasets (deterministic given seed):
// uniform, sequential, gapped, clustered (Gaussian-mixture-like), zipf
// (heavy-tailed gaps, books-like). n is the number of draws before dedup, so
// the resulting unique size may be slightly smaller for uniform/clustered.
std::vector<std::pair<std::string, Keys>> make_synthetic_datasets(std::size_t n, std::uint64_t seed);

} // namespace epsdelta
