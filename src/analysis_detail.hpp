#pragma once
#include "rtlq/analysis.hpp"

namespace rtlq::detail {
// Validate the independent source and reject oversized runs before solving.
const Node& checkRun(const HardwareGraph& graph, const std::string& source,
                     std::size_t samples, bool mixed);
DcResult solveDcAt(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts,
                   const std::string& source, double value);
} // namespace rtlq::detail
