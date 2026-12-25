#pragma once
#include "rtlq/graph.hpp"

namespace rtlq {
// Load a digital-only "rtlq graph --json" export. A supplied top must match.
GraphSpec readRtlGraph(const std::string& file, std::string& top);
} // namespace rtlq
