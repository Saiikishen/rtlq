#include "analysis_detail.hpp"
#include "rtlq/circuit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <utility>

namespace rtlq {
namespace {
struct Lane {
    std::string id;
    Bit bit;
    std::string label() const { return id + "[" + std::to_string(bit) + "]"; }
};
struct Port {
    std::string net;
    Lane lane;
};

struct Wiring {
    std::map<std::string, const Node*> nodes;
    std::map<std::string, std::vector<const Edge*>> inputs;
    std::map<std::string, Port> adcs, dacs;
    std::map<std::string, bool> fixed;

    Wiring(const HardwareGraph& graph, const Bias& bias) {
        for (const auto& node : graph.nodes()) {
            const auto id = node.id();
            nodes.emplace(id, &node);
            if (node.kind != Kind::Bridge) continue;
            if (node.model == "adc") {
                if (!bias.adc.contains(id) || !std::isfinite(bias.adc.at(id)))
                    throw DcError("Provide a finite --adc threshold for " + id);
                adcs.emplace(id, Port{});
            } else if (node.model == "dac") {
                if (!bias.dac.contains(id)) throw DcError("Provide --dac levels for " + id);
                const auto [lo, hi] = bias.dac.at(id);
                if (!std::isfinite(lo) || !std::isfinite(hi) || lo >= hi)
                    throw DcError("Expected finite low < high for " + id);
                dacs.emplace(id, Port{});
            } else throw DcError("Unsupported bridge " + id);
        }
        if (bias.adc.size() != adcs.size() || bias.dac.size() != dacs.size())
            throw DcError("Unrecognized ADC or DAC setting");
        if (graph.incomplete() && (!adcs.empty() || !dacs.empty()))
            throw DcError("Incomplete RTL graph cannot establish a mixed-signal operating point");

        for (const auto& edge : graph.edges()) {
            if (edge.role == Role::Data) inputs[edge.to].push_back(&edge);
            if (edge.role != Role::Adc && edge.role != Role::Dac) continue;
            auto& ports = edge.role == Role::Adc ? adcs : dacs;
            const bool fromBridge = nodes.at(edge.from)->kind == Kind::Bridge;
            const auto& id = fromBridge ? edge.from : edge.to;
            if (!ports.contains(id) || edge.width != 1) throw DcError("Invalid bridge " + id);
            auto& port = ports.at(id);
            const auto& other = fromBridge ? edge.to : edge.from;
            if (nodes.at(other)->kind == Kind::Net) {
                if (!port.net.empty()) throw DcError("Multiple nets on " + id);
                port.net = other;
            } else {
                if (!port.lane.id.empty()) throw DcError("Multiple digital bits on " + id);
                port.lane = {other, fromBridge ? edge.dstLow : edge.srcLow};
            }
        }
        for (const auto* ports : {&adcs, &dacs})
            for (const auto& [id, p] : *ports)
                if (p.net.empty() || p.lane.id.empty()) throw DcError("Missing bridge pin on " + id);

        for (const auto& [name, value] : bias.bits) {
            const auto [id, lo, hi] = graph.select(name);
            const auto kind = nodes.at(id)->kind;
            if (lo != hi || (kind != Kind::Input && kind != Kind::Register))
                throw TargetError("--set requires a single input or register bit: " + name);
            if (!fixed.emplace(Lane{id, lo}.label(), value).second)
                throw TargetError("Duplicate --set for " + name);
        }
    }

    // Evaluate only the exact lanes needed for DACs. A stored bit cuts the
    // combinational cone. Multiple fan-ins are valid only for bitwise AND.
    bool evaluate(const Lane& lane, std::map<std::string, bool>& known,
                  std::set<std::string>& active) const {
        const auto label = lane.label();
        if (auto it = known.find(label); it != known.end()) return it->second;
        const auto kind = nodes.at(lane.id)->kind;
        if (kind == Kind::Input || kind == Kind::Register)
            throw DcError("Missing --set for " + label);
        if (active.size() >= 256 || known.size() >= 65536)
            throw DcError("Digital evaluation limit at " + label);
        if (!active.insert(label).second) throw DcError("Combinational cycle at " + label);
        bool result = true, mapped = false, andGate = false;
        if (auto it = inputs.find(lane.id); it != inputs.end()) {
            for (const auto* e : it->second) {
                if (lane.bit < e->dstLow || lane.bit - e->dstLow >= e->width) continue;
                const auto& op = e->operation;
                if (op != "and" && op != "assign" && op != "input_binding" && op != "output_binding")
                    throw DcError("Unsupported operation at " + label);
                if (mapped && (!andGate || op != "and")) throw DcError("Multiple drivers at " + label);
                mapped = true;
                andGate = op == "and";
                const Lane source{e->from, e->srcLow + (lane.bit - e->dstLow)};
                // Require complete stimuli, including inputs masked by another operand.
                result &= evaluate(source, known, active);
            }
        }
        if (!mapped) throw DcError("Undriven bit " + label);
        active.erase(label);
        known.emplace(label, result);
        return result;
    }
};

template<class Solve>
OperatingPoint consistentPoint(const Wiring& wiring, const Bias& bias, Solve solve,
                               const std::string& mode) {
    // Exhaustive enumeration avoids guessing startup values in analog feedback.
    // At most 64 linear solves. Accept exactly one self-consistent operating point.
    if (wiring.dacs.size() > 6) throw DcError(mode + " analysis supports at most 6 DACs");
    const unsigned count = 1u << wiring.dacs.size();
    std::optional<OperatingPoint> match;
    for (unsigned mask = 0; mask < count; ++mask) {
        std::map<std::string, double> volts;
        OperatingPoint candidate;
        unsigned index = 0;
        for (const auto& [id, p] : wiring.dacs) {
            const bool bit = (mask & (1u << index++)) != 0;
            const auto levels = bias.dac.at(id);
            const double v = bit ? levels.high : levels.low;
            volts.emplace(id, v);
            candidate.drives.push_back({id, p.net, p.lane.label(), bit, v});
        }
        candidate.analog = solve(volts);
        candidate.logic = wiring.fixed;
        for (const auto& [id, p] : wiring.adcs) {
            const double v = candidate.analog.volts.at(p.net);
            const bool bit = v >= bias.adc.at(id);
            if (!candidate.logic.emplace(p.lane.label(), bit).second)
                throw DcError("Conflicting input drives at " + p.lane.label());
            candidate.samples.push_back({id, p.net, p.lane.label(), bit, v});
        }
        std::set<std::string> active;
        bool valid = true;
        for (const auto& drive : candidate.drives) {
            const auto& lane = wiring.dacs.at(drive.bridge).lane;
            if (wiring.evaluate(lane, candidate.logic, active) != drive.bit) valid = false;
        }
        if (!valid) continue;
        if (match) throw DcError("Multiple consistent " + mode + " operating points in mixed-signal feedback");
        match = std::move(candidate);
    }
    if (!match) throw DcError("No consistent " + mode + " operating point in mixed-signal feedback");
    return std::move(*match);
}

// Each interval ends at a stimulus edge or the requested stop time. Compute
// samples from the origin of the interval to avoid accumulated rounding error.
void appendInterval(std::vector<double>& time, double end, double step) {
    const double start = time.back();
    if (start == end) return;
    for (unsigned i = 1; ; ++i) {
        if (time.size() >= 10001) throw std::invalid_argument("Transient exceeds 10001 samples");
        double next = start + double(i) * step;
        if (end - next <= 8 * std::numeric_limits<double>::epsilon() * end) next = end;
        if (next <= time.back()) throw std::invalid_argument("Time step is below numerical resolution");
        time.push_back(next);
        if (next == end) break;
    }
}

// Measure against a separate steady-state solve, never against the last
// simulated sample. Require at least two in-band samples through the stop.
void measureSettling(TransientResponse& result, const DcResult& final, double delay) {
    for (auto& w : result.waves) {
        if (w.unit == "bit") continue;
        const double goal = (w.unit == "V" ? final.volts : final.amps).at(w.target);
        w.finalDc = goal;
        const double swing = std::abs(goal - w.values.front());
        if (!std::isfinite(swing) || swing <= 1e-12 + 1e-9 * std::abs(goal)) continue;
        auto first = w.values.size();
        while (first && std::abs(w.values[first - 1] - goal) <= 0.02 * swing) --first;
        if (first + 1 < w.values.size() && result.seconds[first] > delay)
            w.settling2PercentSeconds = result.seconds[first] - delay;
    }
}
} // namespace

OperatingPoint operatingPoint(const HardwareGraph& graph, const Bias& bias) {
    const Wiring wiring(graph, bias);
    return consistentPoint(wiring, bias, [&](const auto& volts) { return solveDc(graph, volts); }, "DC");
}

TransientResponse transient(const HardwareGraph& graph, const Transient& run, const Bias& bias) {
    if (run.targets.empty() || run.targets.size() > 6)
        throw std::invalid_argument("Choose one to six transient targets");
    if (!std::isfinite(run.to) || !std::isfinite(run.step) || !std::isfinite(run.stop) ||
        !std::isfinite(run.delay) || run.step <= 0 || run.stop <= 0 ||
        run.delay < 0 || run.delay >= run.stop)
        throw std::invalid_argument("Expected a finite stimulus, step > 0 and 0 <= delay < stop");
    double fall = run.stop;
    if (run.width) {
        const double end = run.delay + *run.width;
        if (!std::isfinite(end) || end <= run.delay)
            throw std::invalid_argument("Pulse width must be positive and representable");
        if (run.stop - end > 8 * std::numeric_limits<double>::epsilon() * run.stop) fall = end;
    }
    TransientResponse result{};
    auto& time = result.seconds;
    time.push_back(0);
    appendInterval(time, run.delay, run.step);
    appendInterval(time, fall, run.step);
    appendInterval(time, run.stop, run.step);
    const auto& source = detail::checkRun(graph, run.source, time.size() + !run.width, true);
    result.initial = parseSpiceValue(source.value);
    result.sourceUnit = source.model == "V" ? "V" : "A";
    const Wiring wiring(graph, bias);
    std::set<std::string> seen;
    for (const auto& id : run.targets) {
        if (!seen.insert(id).second) throw std::invalid_argument("Duplicate target: " + id);
        const auto kind = wiring.nodes.at(graph.select(id).id)->kind;
        std::string unit;
        if (kind == Kind::Net || kind == Kind::Reference) unit = "V";
        else if (kind == Kind::Device) unit = "A";
        else if (kind == Kind::Bridge) unit = "bit";
        else throw TargetError("Transient target must be a net, device or bridge: " + id);
        result.waves.push_back({id, unit, {}, {}, {}});
        result.waves.back().values.reserve(time.size());
    }

    // Start at the unmodified deck's steady state. Each trial DAC assignment
    // uses the same previous capacitor voltages and inductor currents. Commit
    // the new history only after finding a unique matching assignment.
    auto previous = consistentPoint(wiring, bias, [&](const auto& v) { return solveDc(graph, v); }, "DC");
    std::map<std::string, bool> bits;
    for (std::size_t i = 0; i < time.size(); ++i) {
        if (i) {
            const double value = time[i] > run.delay && time[i] <= fall ? run.to : result.initial;
            try {
                previous = consistentPoint(wiring, bias, [&](const auto& v) {
                    return solveStep(graph, v, previous.analog, time[i] - time[i - 1], run.source, value);
                }, "transient");
            } catch (const DcError& e) {
                throw DcError("Transient sample " + std::to_string(i) + ": " + e.what());
            }
        }
        auto observe = [&](const std::vector<Conversion>& conversions, const char* kind) {
            for (const auto& c : conversions) {
                if (i && bits.at(c.bridge) != c.bit) {
                    if (result.transitions.size() >= 10000) throw DcError("Exceeded 10000 bridge transitions");
                    result.transitions.push_back({c.bridge, c.signal, kind, i, c.bit});
                }
                bits[c.bridge] = c.bit;
            }
        };
        observe(previous.samples, "adc");
        observe(previous.drives, "dac");
        for (auto& w : result.waves) {
            if (w.unit == "V") w.values.push_back(previous.analog.volts.at(w.target));
            else if (w.unit == "A") w.values.push_back(previous.analog.amps.at(w.target));
            else w.values.push_back(bits.at(w.target) ? 1.0 : 0.0);
        }
    }
    if (!run.width) {
        try {
            const auto final = consistentPoint(wiring, bias, [&](const auto& v) {
                return detail::solveDcAt(graph, v, run.source, run.to);
            }, "DC");
            measureSettling(result, final.analog, run.delay);
        } catch (const DcError&) {
            // Ambiguous final DC feedback does not invalidate a finite
            // transient with unique history-dependent steps. Leave metrics null.
        }
    }
    return result;
}
} // namespace rtlq
