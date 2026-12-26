#pragma once
#include "rtlq/linear.hpp"
#include "rtlq/mixed.hpp"
#include <optional>

namespace rtlq {
// Source and probe names are canonical graph IDs. Frequency is in Hz, time in s.
struct AcSweep {
    std::string source, target;
    double startHz, stopHz;
    unsigned points;
};

struct FrequencyResponse {
    std::string sourceUnit, targetUnit;
    std::vector<double> hz;
    std::vector<std::complex<double>> values;
    std::size_t peakIndex = 0;
    // Nearest half-power crossings around the largest sampled response.
    std::optional<double> lowerHz, upperHz;
};

FrequencyResponse frequencyResponse(const HardwareGraph& graph, const AcSweep& sweep);

struct Transient {
    std::string source;
    std::vector<std::string> targets;
    double to, step, stop;
    double delay = 0;
    std::optional<double> width; // If set, return to the deck value after this duration.
};

struct Waveform {
    std::string target, unit;
    std::vector<double> values;
    // Available for analog probes of a step with a unique final DC solution.
    std::optional<double> finalDc, settling2PercentSeconds;
};
struct Transition {
    std::string bridge, signal, kind;
    std::size_t index; // First sample with the new bit. The preceding sample has the old bit.
    bool bit;
};
struct TransientResponse {
    double initial;
    std::string sourceUnit;
    std::vector<double> seconds;
    std::vector<Waveform> waves;
    std::vector<Transition> transitions;
};

TransientResponse transient(const HardwareGraph& graph, const Transient& run, const Bias& bias = {});
} // namespace rtlq
