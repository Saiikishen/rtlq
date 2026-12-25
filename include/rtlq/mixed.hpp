#pragma once
#include "rtlq/dc.hpp"

namespace rtlq {
struct Levels {
    double low, high;
};
struct Bias {
    std::map<std::string, double> adc; // bridge ID -> threshold (V)
    std::map<std::string, Levels> dac; // bridge ID -> output levels (V)
    std::map<std::string, bool> bits;  // input or stored bit -> fixed value
};

struct Conversion {
    std::string bridge, net, signal;
    bool bit;
    double volts;
};
struct OperatingPoint {
    DcResult analog;
    std::map<std::string, bool> logic;
    std::vector<Conversion> samples, drives;
};

// Find the unique consistent assignment of ideal DAC levels for a static
// circuit. Registers are explicit state inputs. No clock events are scheduled.
OperatingPoint operatingPoint(const HardwareGraph& graph, const Bias& bias = {});
} // namespace rtlq
