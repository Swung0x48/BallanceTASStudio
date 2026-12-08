#pragma once

#include "trace.hpp"

#include <memory>

struct bts_comparison {
    std::vector<int64_t> frame;
    std::vector<double> s, time, dt, lateral, speed_diff, gap;
    std::vector<uint8_t> diverged;
    std::vector<bts_split> splits;
    std::vector<std::string> split_names;
};

namespace bts {
std::unique_ptr<bts_comparison> compare_traces(const bts_trace& ref, const bts_trace& other, const bts_compare_options& o);
}
