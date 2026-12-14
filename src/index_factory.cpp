#include "index_factory.hpp"

#include "binary_search_index.hpp"
#include "pgm_index_wrapper.hpp"
#include "tlx_btree_wrapper.hpp"
#include "two_stage_rmi.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <utility>

namespace epsdelta {
namespace {

std::string lower_cased(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

std::string canonical_index_name(const std::string& name) {
    const std::string n = lower_cased(name);
    if (n == "binary" || n == "binarysearch" || n == "binary_search" || n == "binary-search") {
        return "binary";
    }
    if (n == "rmi" || n == "two_stage_rmi" || n == "twostagermi" || n == "two-stage-rmi") {
        return "rmi";
    }
    if (n == "pgm" || n == "pgm_index" || n == "pgm-index" || n == "pgmindex") {
        return "pgm";
    }
    if (n == "tlx" || n == "btree" || n == "tlx_btree" || n == "tlxbtree" || n == "tlx-btree") {
        return "tlx_btree";
    }
    return "";
}

bool index_available(const std::string& name) {
    const std::string c = canonical_index_name(name);
    if (c.empty()) {
        return false;
    }
    if (c == "pgm") {
#if EPSDELTA_HAVE_PGM
        return true;
#else
        return false;
#endif
    }
    if (c == "tlx_btree") {
#if EPSDELTA_HAVE_TLX
        return true;
#else
        return false;
#endif
    }
    return true; // binary, rmi are always compiled in
}

std::unique_ptr<IIndex> make_index(const IndexConfig& config) {
    const std::string c = canonical_index_name(config.name);
    if (c == "binary") {
        return std::make_unique<BinarySearchIndex>();
    }
    if (c == "rmi") {
        return std::make_unique<TwoStageRMI>(TwoStageRMI::Params{config.rmi_buckets, config.rmi_mode});
    }
    if (c == "pgm") {
#if EPSDELTA_HAVE_PGM
        return std::make_unique<PGMIndexWrapper>(config.pgm_epsilon);
#else
        return nullptr;
#endif
    }
    if (c == "tlx_btree") {
#if EPSDELTA_HAVE_TLX
        return std::make_unique<TlxBTreeWrapper>();
#else
        return nullptr;
#endif
    }
    return nullptr;
}

std::string config_label(const IndexConfig& config, const IIndex* built) {
    const std::string c = canonical_index_name(config.name);
    if (c == "rmi") {
        return "buckets=" + std::to_string(config.rmi_buckets) + ";mode=" + to_string(config.rmi_mode);
    }
    if (c == "pgm") {
        std::string label = "eps=" + std::to_string(config.pgm_epsilon);
        if (built != nullptr) {
            if (const auto* pgm = dynamic_cast<const PGMIndexWrapper*>(built)) {
                label += ";actual_eps=" + std::to_string(pgm->actual_epsilon());
            }
        }
        return label;
    }
    return c; // binary / tlx_btree have no parameters; unknown names echo canonical ("")
}

} // namespace epsdelta
