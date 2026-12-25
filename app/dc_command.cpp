#include "dc_command.hpp"
#include "rtlq/circuit.hpp"

#include <iomanip>
#include <iostream>
#include <nlohmann/json.hpp>

namespace rtlq {
void addBias(Bias& bias, const std::string& option, const std::string& argument) {
    const auto pos = argument.find('=');
    if (!pos || pos == std::string::npos || pos + 1 == argument.size())
        throw std::invalid_argument("Expected " + option + " NAME=VALUE");
    auto key = argument.substr(0, pos);
    const auto value = argument.substr(pos + 1);
    bool added = false;
    if (option == "--set") {
        if (value != "0" && value != "1") throw std::invalid_argument("--set expects 0 or 1");
        added = bias.bits.emplace(key, value == "1").second;
    } else {
        for (char& c : key)
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (!key.starts_with("bridge:")) key = "bridge:" + key;
        try {
            if (option == "--adc") {
                added = bias.adc.emplace(key, parseSpiceValue(value)).second;
            } else {
                const auto sep = value.find(',');
                if (sep == std::string::npos) throw std::invalid_argument("--dac expects NAME=LOW,HIGH");
                const Levels levels{parseSpiceValue(value.substr(0, sep)),
                                    parseSpiceValue(value.substr(sep + 1))};
                if (levels.low >= levels.high) throw std::invalid_argument("--dac requires LOW < HIGH");
                added = bias.dac.emplace(key, levels).second;
            }
        } catch (const BuildError& e) {
            throw std::invalid_argument(option + " " + e.what());
        }
    }
    if (!added) throw std::invalid_argument("Duplicate " + option + " for " + key);
}

void printDc(const OperatingPoint& point, const Bias& bias, const std::string& top, bool json) {
    if (!json) {
        std::cout << std::setprecision(12) << "DC operating point (reference net:0)\n";
        for (const auto& [id, v] : point.analog.volts) std::cout << "  " << id << " = " << v << " V\n";
        for (const auto& [id, i] : point.analog.amps) std::cout << "  " << id << " = " << i << " A\n";
        for (const auto& c : point.samples)
            std::cout << "  " << c.bridge << " " << c.net << " (" << c.volts << " V, threshold "
                      << bias.adc.at(c.bridge) << " V) -> " << c.signal << " = " << c.bit << '\n';
        for (const auto& c : point.drives)
            std::cout << "  " << c.bridge << " " << c.signal << " (" << c.bit << ") -> "
                      << c.net << " = " << c.volts << " V\n";
        return;
    }
    using Json = nlohmann::json;
    Json result{{"schema", dcSchema}, {"analysis", "dc"}, {"status", "ok"}, {"top", top},
                {"reference", "net:0"}, {"volts", point.analog.volts}, {"amps", point.analog.amps},
                {"logic", point.logic}, {"adc", Json::array()}, {"dac", Json::array()}};
    for (const auto& c : point.samples)
        result["adc"].push_back({{"id", c.bridge}, {"net", c.net}, {"signal", c.signal},
                                 {"volts", c.volts}, {"threshold", bias.adc.at(c.bridge)}, {"bit", c.bit}});
    for (const auto& c : point.drives) {
        const auto levels = bias.dac.at(c.bridge);
        result["dac"].push_back({{"id", c.bridge}, {"net", c.net}, {"signal", c.signal},
                                 {"low", levels.low}, {"high", levels.high}, {"bit", c.bit}, {"volts", c.volts}});
    }
    std::cout << result.dump() << '\n';
}
} // namespace rtlq
