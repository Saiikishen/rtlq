#pragma once
#include "rtlq/graph.hpp"
#include <map>
#include <stdexcept>
#include <string>

namespace rtlq {
struct DcError : std::runtime_error { using std::runtime_error::runtime_error; };

struct DcResult {
    std::map<std::string, double> volts; // net ID, relative to net:0
    std::map<std::string, double> amps;  // device ID, p to n, or DAC ID, net to reference
};

// Static linear operating point. ADCs draw no current. Each DAC needs an
// explicit drive in volts, keyed by its bridge ID. No RTL logic is evaluated.
DcResult solveDc(const HardwareGraph& graph,
                 const std::map<std::string, double>& dacVolts = {});
} // namespace rtlq
