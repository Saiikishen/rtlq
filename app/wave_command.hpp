#pragma once
#include "rtlq/analysis.hpp"

namespace rtlq {
inline constexpr auto waveSchema = "rtlq/phase4";

struct WaveCommand {
    bool ac, json;
    bool csv = false, svg = false;
    std::map<std::string, std::string> options;
    std::vector<std::string> targets;

    WaveCommand(bool acMode, bool asJson) : ac(acMode), json(asJson) {}
    bool consume(const std::string& flag, int& i, int argc, char** argv);
    void run(const HardwareGraph& graph, const Bias& bias, const std::string& top) const;
};
} // namespace rtlq
