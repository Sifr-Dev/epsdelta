#pragma once

#include "index.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace epsdelta {

// Baseline: owns a copy of the sorted keys and answers with std::lower_bound.
class BinarySearchIndex final : public IIndex {
public:
    BinarySearchIndex() = default;
    explicit BinarySearchIndex(const std::vector<std::uint64_t>& data) { build(data); }

    void build(const std::vector<std::uint64_t>& data) override { data_ = data; }

    std::size_t lower_bound(std::uint64_t key) const override {
        return static_cast<std::size_t>(
            std::lower_bound(data_.begin(), data_.end(), key) - data_.begin());
    }

    // Index-only overhead is just the owning vector object; there is no
    // auxiliary structure beyond the key array itself.
    std::size_t size_bytes() const override { return sizeof(data_); }
    std::size_t data_bytes() const override { return data_.capacity() * sizeof(std::uint64_t); }
    std::size_t element_count() const override { return data_.size(); }
    std::string name() const override { return "BinarySearch"; }

    const std::vector<std::uint64_t>& data() const { return data_; }

private:
    std::vector<std::uint64_t> data_;
};

} // namespace epsdelta
