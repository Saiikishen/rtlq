#pragma once
#include "rtlq/dc.hpp"
#include <complex>

namespace rtlq {
struct AcResult {
    std::map<std::string, std::complex<double>> volts, amps;
};

// The selected independent source (dev:...) has unit phasor. Other sources
// and ideal DACs have zero small-signal excitation. Currents flow p to n.
AcResult solveAc(const HardwareGraph& graph, const std::string& source, double frequencyHz);

// One backward-Euler step. The previous solution supplies capacitor voltages
// and inductor currents. Only the selected source changes its DC value.
DcResult solveStep(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts,
                   const DcResult& previous, double dt, const std::string& source, double value);
} // namespace rtlq
