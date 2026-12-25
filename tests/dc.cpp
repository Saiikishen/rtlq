#include "rtlq/dc.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace rtlq;
namespace {
void device(GraphSpec& spec, const std::string& path, const std::string& p,
            const std::string& n, const std::string& value) {
    const char type = char('A' + path.front() - 'a');
    spec.nodes.push_back({path, Kind::Device, 1, false, false, std::string(1, type), value, {}});
    auto pin = [&](const std::string& net, const char* name) {
        const auto id = "net:" + net;
        if (std::none_of(spec.nodes.begin(), spec.nodes.end(),
                         [&](const Node& node) { return node.id() == id; }))
            spec.nodes.push_back({net, net == "0" ? Kind::Reference : Kind::Net});
        spec.edges.push_back({"dev:" + path, id, 0, 0, 1, Role::Terminal, name, {}});
    };
    pin(p, "p");
    pin(n, "n");
}

void near(double actual, double expected) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > 1e-16 + 1e-10 * std::abs(expected))
        throw std::runtime_error("Expected " + std::to_string(expected) + ", got " +
                                 std::to_string(actual));
}

void reject(const HardwareGraph& graph, const std::string& reason,
            const std::map<std::string, double>& drives = {}) {
    try { solveDc(graph, drives); }
    catch (const DcError& error) {
        if (std::string(error.what()).find(reason) != std::string::npos) return;
        throw;
    }
    throw std::runtime_error("Expected DC rejection for " + reason);
}

void divider() {
    GraphSpec spec;
    device(spec, "vs", "in", "0", "5");
    device(spec, "r1", "in", "tap", "1k");
    device(spec, "r2", "tap", "return", "3k");
    device(spec, "c1", "tap", "0", "100n");
    device(spec, "l1", "return", "0", "1m");
    const auto point = solveDc(HardwareGraph(spec));
    near(point.volts.at("net:0"), 0);
    near(point.volts.at("net:tap"), 3.75);
    near(point.volts.at("net:return"), 0);
    near(point.amps.at("dev:vs"), -0.00125);
    near(point.amps.at("dev:r1"), 0.00125);
    near(point.amps.at("dev:r2"), 0.00125);
    near(point.amps.at("dev:l1"), 0.00125);
    near(point.amps.at("dev:c1"), 0);
}

void currentAndVoltage() {
    GraphSpec spec;
    device(spec, "i1", "0", "a", "2M");
    device(spec, "v1", "a", "b", "2");
    device(spec, "r1", "a", "0", "2k");
    device(spec, "r2", "b", "0", "2k");
    const auto point = solveDc(HardwareGraph(spec));
    near(point.volts.at("net:a"), 3);
    near(point.volts.at("net:b"), 1);
    near(point.amps.at("dev:i1"), 0.002);
    near(point.amps.at("dev:v1"), 0.0005);

    GraphSpec scaled;
    device(scaled, "v1", "a", "0", "-2");
    device(scaled, "r1", "a", "0", "1f");
    device(scaled, "r2", "a", "b", "1T");
    device(scaled, "r3", "b", "0", "1T");
    const auto extreme = solveDc(HardwareGraph(scaled));
    near(extreme.volts.at("net:b"), -1);
    near(extreme.amps.at("dev:r1"), -2e15);
    near(extreme.amps.at("dev:r2"), -1e-12);
}

void bridges() {
    GraphSpec spec;
    spec.nodes = {{"a", Kind::Input}, {"y", Kind::Output},
                  {"sense", Kind::Bridge, 1, false, false, "adc", {}, {}},
                  {"drive", Kind::Bridge, 1, false, false, "dac", {}, {}}};
    spec.edges = {{"net:tap", "bridge:sense", 0, 0, 1, Role::Adc, "adc", {}},
                  {"bridge:sense", "sig:a", 0, 0, 1, Role::Adc, "adc", {}},
                  {"sig:y", "bridge:drive", 0, 0, 1, Role::Dac, "dac", {}},
                  {"bridge:drive", "net:out", 0, 0, 1, Role::Dac, "dac", {}}};
    device(spec, "v1", "in", "0", "3");
    device(spec, "r1", "in", "tap", "1k");
    device(spec, "r2", "tap", "out", "1k");
    const HardwareGraph graph(spec);
    const auto point = solveDc(graph, {{"bridge:drive", 1}});
    near(point.volts.at("net:tap"), 2);
    near(point.amps.at("bridge:drive"), 0.001);
    if (point.amps.contains("bridge:sense")) throw std::runtime_error("ADC loaded the circuit");
    near(solveDc(graph, {{"bridge:drive", -1}}).volts.at("net:tap"), 1);
    reject(graph, "Missing DAC");
    reject(graph, "Unknown DAC", {{"bridge:drive", 0}, {"bridge:sense", 1}});
    reject(graph, "Non-finite", {{"bridge:drive", std::numeric_limits<double>::infinity()}});
}

void errors() {
    GraphSpec spec;
    device(spec, "r1", "a", "b", "1k");
    reject(HardwareGraph(spec), "net:0");
    device(spec, "c1", "a", "0", "1p");
    reject(HardwareGraph(spec), "Singular");
    device(spec, "v1", "a", "0", "1");
    device(spec, "v2", "a", "0", "2");
    reject(HardwareGraph(spec), "Singular");
    spec.edges.pop_back();
    reject(HardwareGraph(spec), "Missing DC pin");

    GraphSpec overflow;
    device(overflow, "i1", "0", "a", "1e300");
    device(overflow, "r1", "a", "0", "1T");
    reject(HardwareGraph(overflow), "numerical overflow");
    overflow.nodes.front().model = "D";
    reject(HardwareGraph(overflow), "Unsupported DC device");

    GraphSpec large;
    for (unsigned i = 0; i < 513; ++i)
        large.nodes.push_back({"n" + std::to_string(i), Kind::Net});
    reject(HardwareGraph(large), "512");
}
} // namespace

int main() {
    try {
        divider();
        currentAndVoltage();
        bridges();
        errors();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
