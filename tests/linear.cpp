#include "rtlq/linear.hpp"
#include "rtlq/dc.hpp"

#include <cmath>
#include <complex>
#include <iostream>
#include <limits>
#include <numbers>
#include <sstream>
#include <stdexcept>

using namespace rtlq;
namespace {
using Complex = std::complex<double>;
constexpr double f0 = 1000 / (2 * std::numbers::pi); // 1,000 rad/s

void near(Complex actual, Complex expected) {
    if (std::abs(actual - expected) <= 1e-12 + 1e-10 * std::abs(expected)) return;
    std::ostringstream error;
    error << "Expected " << expected << ", got " << actual;
    throw std::runtime_error(error.str());
}

template<typename Call>
void reject(Call call) {
    try { call(); }
    catch (const DcError&) { return; }
    throw std::runtime_error("Invalid analysis request accepted");
}

void device(GraphSpec& spec, std::string id, std::string p, std::string n, std::string value) {
    const char type = char('A' + id.front() - 'a');
    spec.nodes.push_back({id, Kind::Device, 1, false, false, std::string(1, type), value, {}});
    spec.edges.push_back({"dev:" + id, "net:" + p, 0, 0, 1, Role::Terminal, "p", {}});
    spec.edges.push_back({"dev:" + id, "net:" + n, 0, 0, 1, Role::Terminal, "n", {}});
}

void resonance() {
    GraphSpec spec;
    spec.nodes = {{"0", Kind::Reference}, {"in", Kind::Net}, {"a", Kind::Net},
                  {"b", Kind::Net}, {"bias", Kind::Net}};
    device(spec, "v1", "in", "bias", "3");
    device(spec, "v2", "bias", "0", "5");
    device(spec, "r1", "in", "a", "10");
    device(spec, "l1", "a", "b", "10m");
    device(spec, "c1", "b", "0", "100u");
    device(spec, "i1", "b", "0", "2m");
    const HardwareGraph graph(spec);
    // At resonance the +j10 and -j10 impedances cancel, leaving just 10 ohms.
    const auto ac = solveAc(graph, "dev:v1", f0);
    near(ac.volts.at("net:b"), {0, -1});
    near(ac.volts.at("net:a"), 0);
    near(ac.volts.at("net:in"), 1);
    near(ac.amps.at("dev:l1"), 0.1);
    near(ac.amps.at("dev:v1"), -0.1);
    near(ac.amps.at("dev:i1"), 0);

    const auto above = solveAc(graph, "dev:v1", 2 * f0);
    const auto current = 1.0 / Complex(10, 20 - 5);
    near(above.amps.at("dev:c1"), current);
    near(above.volts.at("net:b"), Complex(0, -5) * current);
    reject([&] { solveAc(graph, "dev:r1", f0); });
    reject([&] { solveAc(graph, "dev:v1", 0); });
    reject([&] { solveAc(graph, "dev:v1", std::numeric_limits<double>::infinity()); });
}

void currentDrivenRC() {
    GraphSpec spec;
    spec.nodes = {{"0", Kind::Reference}, {"tap", Kind::Net}, {"bias", Kind::Net},
                  {"y", Kind::Output}, {"ref", Kind::Bridge, 1, false, false, "dac", {}, {}}};
    spec.edges = {{"sig:y", "bridge:ref", 0, 0, 1, Role::Dac, "dac", {}},
                  {"bridge:ref", "net:bias", 0, 0, 1, Role::Dac, "dac", {}}};
    device(spec, "i1", "0", "tap", "10m");
    device(spec, "r1", "tap", "bias", "1k");
    device(spec, "c1", "bias", "tap", "1u");
    const HardwareGraph graph(spec);
    const auto ac = solveAc(graph, "dev:i1", f0);
    near(ac.volts.at("net:bias"), 0);
    near(ac.volts.at("net:tap"), {500, -500});
    near(ac.amps.at("dev:c1"), {-0.5, -0.5});
    near(ac.amps.at("bridge:ref"), 1);

    // Reverse the current. With dt = RC, the differential voltage moves
    // halfway from 10 V to -2 V. Next move both capacitor pins via the DAC.
    auto initial = solveDc(graph, {{"bridge:ref", 2}});
    near(initial.volts.at("net:tap"), 12);
    const auto first = solveStep(graph, {{"bridge:ref", 2}}, initial, 1e-3, "dev:i1", -0.002);
    near(first.volts.at("net:tap"), 6);
    near(first.amps.at("dev:c1"), 0.006);
    const auto next = solveStep(graph, {{"bridge:ref", -1}}, first, 5e-4, "dev:i1", -0.002);
    near(next.volts.at("net:tap"), 1);
    near(next.amps.at("dev:c1"), 0.004);
    near(next.amps.at("bridge:ref"), -0.002);
    initial.volts.erase("net:bias");
    reject([&] { solveStep(graph, {{"bridge:ref", 2}}, initial, 1e-3, "dev:i1", 0); });
}

void inductorHistory() {
    GraphSpec spec;
    spec.nodes = {{"0", Kind::Reference}, {"in", Kind::Net}, {"out", Kind::Net}};
    device(spec, "v1", "in", "0", "-2");
    device(spec, "r1", "in", "out", "100");
    device(spec, "l1", "out", "0", "100m");
    const HardwareGraph graph(spec);
    auto initial = solveDc(graph);
    near(initial.amps.at("dev:l1"), -0.02);
    // L / dt = R, so each backward Euler step halves the error to 40 mA.
    const auto first = solveStep(graph, {}, initial, 1e-3, "dev:v1", 4);
    near(first.amps.at("dev:l1"), 0.01);
    near(first.volts.at("net:out"), 3);
    const auto next = solveStep(graph, {}, first, 1e-3, "dev:v1", 4);
    near(next.amps.at("dev:l1"), 0.025);
    near(next.volts.at("net:out"), 1.5);
    reject([&] { solveStep(graph, {}, initial, 0, "dev:v1", 4); });
    reject([&] { solveStep(graph, {}, initial, 1e-3, "dev:missing", 4); });
    initial.amps["dev:l1"] = std::numeric_limits<double>::quiet_NaN();
    reject([&] { solveStep(graph, {}, initial, 1e-3, "dev:v1", 4); });
}
} // namespace

int main() {
    try {
        resonance();
        currentDrivenRC();
        inductorHistory();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
