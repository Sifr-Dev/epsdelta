#pragma once

#include "index.hpp"

#include <cstddef>
#include <memory>
#include <string>

namespace epsdelta {

struct IndexConfig {
    std::string name = "binary"; // binary | rmi | pgm | tlx (aliases accepted)
    std::size_t pgm_epsilon = 64;
    std::size_t rmi_buckets = 1024;
    LastMileMode rmi_mode = LastMileMode::Binary;
};

// Canonical names: "binary", "rmi", "pgm", "tlx_btree".
// Accepted aliases: binarysearch/binary_search, two_stage_rmi/rmi,
// pgm_index/pgm-index, btree/tlx_btree/tlxbtree. Case-insensitive.
// Returns nullptr for an unrecognised name, and also when the requested
// index was not compiled in (PGM/TLX fetch disabled) -- use
// index_available() to distinguish and report cleanly.
std::unique_ptr<IIndex> make_index(const IndexConfig& config);
bool index_available(const std::string& name);
std::string canonical_index_name(const std::string& name); // "" if unknown

// Deterministic config label for CSV output (semicolon-separated, no commas).
// For PGM the *actual* (dispatched) epsilon is annotated once built.
std::string config_label(const IndexConfig& config, const IIndex* built = nullptr);

} // namespace epsdelta
