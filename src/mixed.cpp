#include "rtlq/mixed.hpp"

#include <cmath>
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
} // namespace

OperatingPoint operatingPoint(const HardwareGraph& graph, const Bias& bias) {
    const Wiring wiring(graph, bias);
    // Exhaustive enumeration avoids guessing startup values in analog feedback.
    // At most 64 linear solves. Accept exactly one self-consistent operating point.
    if (wiring.dacs.size() > 6) throw DcError("DC analysis supports at most 6 DACs");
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
        candidate.analog = solveDc(graph, volts);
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
        if (match) throw DcError("Multiple consistent DC operating points in mixed-signal feedback");
        match = std::move(candidate);
    }
    if (!match) throw DcError("No consistent DC operating point in mixed-signal feedback");
    return std::move(*match);
}
} // namespace rtlq
