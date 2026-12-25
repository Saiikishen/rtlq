#include "rtlq/graph.hpp"

#include <algorithm>
#include <charconv>
#include <deque>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace rtlq {
const char* describe(Kind k) {
    switch (k) {
        case Kind::Input: return "input";
        case Kind::Output: return "output";
        case Kind::Signal: return "signal";
        case Kind::Register: return "register";
        case Kind::Net: return "net";
        case Kind::Reference: return "reference";
        case Kind::Device: return "device";
        case Kind::Bridge: return "bridge";
    }
    throw BuildError("Invalid node kind");
}

const char* describe(Role r) {
    switch (r) {
        case Role::Data: return "data";
        case Role::Control: return "control";
        case Role::Clock: return "clock";
        case Role::Terminal: return "terminal";
        case Role::Adc: return "adc";
        case Role::Dac: return "dac";
    }
    throw BuildError("Invalid edge role");
}

std::string Node::id() const {
    switch (kind) {
        case Kind::Device: return "dev:" + path;
        case Kind::Bridge: return "bridge:" + path;
        case Kind::Net: case Kind::Reference: return "net:" + path;
        default: return "sig:" + path;
    }
}

namespace {
bool broadcast(Role role) { return role == Role::Clock || role == Role::Control; }
bool digital(Kind kind) {
    return kind == Kind::Input || kind == Kind::Output ||
           kind == Kind::Signal || kind == Kind::Register;
}

bool fits(Bit low, Bit width, Bit limit) {
    return width && low < limit && width <= limit - low;
}

void validate(const Node& src, const Node& dst, const Edge& edge) {
    const auto a = src.kind, b = dst.kind;
    bool valid = false;
    switch (edge.role) {
        case Role::Terminal:
            valid = a == Kind::Device && (b == Kind::Net || b == Kind::Reference);
            break;
        case Role::Adc:
            valid = (a == Kind::Net && b == Kind::Bridge) ||
                    (a == Kind::Bridge && b == Kind::Input);
            break;
        case Role::Dac:
            valid = ((a == Kind::Output || src.output) && b == Kind::Bridge) ||
                    (a == Kind::Bridge && b == Kind::Net);
            break;
        case Role::Data:
            valid = digital(a) && digital(b);
            break;
        case Role::Control: case Role::Clock:
            valid = digital(a) && b == Kind::Register;
            break;
    }
    if (!valid || !fits(edge.srcLow, broadcast(edge.role) ? 1 : edge.width, src.width) ||
        !fits(edge.dstLow, edge.width, dst.width))
        throw BuildError("Invalid dependency: " + edge.from + " -> " + edge.to);
}

std::string label(const Node& n, Bit bit) {
    return digital(n.kind) ? n.path + "[" + std::to_string(bit) + "]" : n.id();
}

void canonicalize(std::vector<std::string>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}
template<class Lookup>
Selection parseTarget(const std::string& target, Lookup lookup) {
    if (target.empty()) throw TargetError("Empty target");
    std::string id = target.find(':') == std::string::npos ? "sig:" + target : target;
    std::optional<Bit> lane;
    if (id.starts_with("sig:") && id.back() == ']') {
        const auto pos = id.rfind('[');
        if (pos == std::string::npos) throw TargetError("Malformed bit select");
        Bit bit{};
        auto end = id.data() + id.size() - 1;
        auto [ptr, ec] = std::from_chars(id.data() + pos + 1, end, bit);
        if (ec != std::errc{} || ptr != end) throw TargetError("Expected one unsigned bit");
        lane = bit;
        id.resize(pos);
    }
    const auto* node = lookup(id);
    if (!node) throw TargetError("Unknown node: " + id);
    if (!node->width || (lane && *lane >= node->width)) throw TargetError("Bit outside signal width");
    if (!lane && node->width > 64) throw TargetError("Select one bit of a bus wider than 64");
    return {id, lane.value_or(0), lane.value_or(node->width - 1)};
}
} // namespace

Selection resolve(const std::string& target, const std::vector<Node>& nodes) {
    return parseTarget(target, [&](const std::string& id) {
        const auto node = std::find_if(nodes.begin(), nodes.end(),
                                      [&](const Node& n) { return n.id() == id; });
        return node == nodes.end() ? nullptr : &*node;
    });
}

Selection HardwareGraph::select(const std::string& target) const {
    return parseTarget(target, [&](const std::string& id) {
        const auto found = index_.find(id);
        return found == index_.end() ? nullptr : &nodes()[found->second];
    });
}

HardwareGraph::HardwareGraph(GraphSpec spec) : spec_(std::move(spec)) {
    auto& nodes = spec_.nodes;
    auto& edges = spec_.edges;
    std::sort(nodes.begin(), nodes.end(), [](const Node& a, const Node& b) {
        return a.id() < b.id();
    });
    adjacency_.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        auto& n = nodes[i];
        if (n.path.empty() || !n.width || (!digital(n.kind) && n.width != 1) ||
            !index_.emplace(n.id(), i).second)
            throw BuildError("Invalid or duplicate node: " + n.id());
        if (n.kind == Kind::Output) n.output = true;
        spec_.incomplete |= n.opaque;
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const auto& edge = edges[i];
        const auto from = index_.find(edge.from), to = index_.find(edge.to);
        if (from == index_.end() || to == index_.end())
            throw BuildError("Missing endpoint: " + edge.from + " -> " + edge.to);
        const auto a = from->second, b = to->second;
        validate(nodes[a], nodes[b], edge);
        adjacency_[a].out.push_back({i, b});
        adjacency_[b].in.push_back({i, a});
        // A device pin is one undirected incidence, even when visited in reverse.
        if (edge.role == Role::Terminal) {
            adjacency_[a].in.push_back({i, b});
            adjacency_[b].out.push_back({i, a});
        }
    }
}

std::vector<Trace> HardwareGraph::trace(const std::string& target, Direction direction,
                                        unsigned throughState) const {
    const auto sel = select(target);
    const auto start = index_.at(sel.id);
    std::vector<Trace> result;
    for (Bit bit = sel.low; bit <= sel.high; ++bit)
        result.push_back(walk(start, bit, direction, throughState));
    return result;
}

Trace HardwareGraph::walk(std::size_t start, Bit lane, Direction direction,
                          unsigned throughState) const {
    const bool forward = direction == Direction::Forward;
    Trace result;
    result.target = label(nodes()[start], lane);
    result.targetId = nodes()[start].id();
    // An unsupported consumer can hide fanout even if the start node is known.
    if (forward && incomplete()) result.unknown.emplace_back("incomplete_graph");
    using Visit = std::tuple<std::size_t, Bit, unsigned>;
    std::deque<Visit> queue{{start, lane, 0}};
    std::set<Visit> seen{queue.front()};
    std::set<std::pair<std::size_t, unsigned>> terminals;
    constexpr std::size_t limit = 4096;
    bool truncated = false;
    while (!queue.empty() && !truncated) {
        const auto [here, bit, depth] = queue.front();
        queue.pop_front();
        const auto& node = nodes()[here];
        const auto hereLabel = label(node, bit);
        if (!digital(node.kind)) {
            result.electrical.push_back(hereLabel);
            // A reference is a boundary, not a shortcut to all grounded devices.
            if (node.kind == Kind::Reference) continue;
        }
        if (!forward && node.kind == Kind::Register && depth == throughState) {
            result.stops.push_back(hereLabel);
            continue;
        }
        if (node.opaque && !forward) {
            result.unknown.push_back(hereLabel);
            continue;
        }
        if (forward && node.output) result.outputs.push_back(hereLabel);
        if (!forward && node.kind == Kind::Input) result.inputs.push_back(hereLabel);

        bool mapped = false;
        const auto& arcs = forward ? adjacency_[here].out : adjacency_[here].in;
        for (const auto& [index, next] : arcs) {
            const auto& edge = edges()[index];
            const auto& other = nodes()[next];
            const bool spread = broadcast(edge.role);
            const Bit base = forward ? edge.srcLow : edge.dstLow;
            const Bit count = forward && spread ? 1 : edge.width;
            if (bit < base || bit - base >= count) continue;
            mapped = true;
            const bool terminal = edge.role == Role::Terminal;
            if (terminal && !terminals.emplace(index, depth).second) continue;
            const bool crossing = (forward ? other : node).kind == Kind::Register;
            const Bit offset = spread ? 0 : bit - base;
            const Bit first = (forward ? edge.dstLow : edge.srcLow) + offset;
            const Bit lanes = forward && spread ? edge.width : 1;
            for (Bit i = 0; i < lanes; ++i) {
                if (result.steps.size() >= limit) {
                    truncated = true;
                    break;
                }
                const auto nextLabel = label(other, first + i);
                const bool normal = terminal ? node.kind == Kind::Device : forward;
                result.steps.push_back({normal ? hereLabel : nextLabel,
                                        normal ? nextLabel : hereLabel,
                                        edge.operation, edge.site, edge.role,
                                        edge.from, edge.to, depth});
                if (crossing && depth == throughState) {
                    result.stops.push_back(nextLabel);
                    continue;
                }
                Visit key{next, first + i, depth + unsigned(crossing)};
                if (seen.insert(key).second) queue.push_back(key);
            }
            if (truncated) break;
        }
        if (!mapped && !forward && digital(node.kind) && node.kind != Kind::Input)
            result.unknown.push_back(hereLabel);
    }
    if (truncated) result.unknown.emplace_back("visit_limit");
    if (!forward && result.inputs.empty() && result.stops.empty() &&
        result.unknown.empty() && result.electrical.empty())
        result.unknown.emplace_back("no_terminal");
    for (auto* group : {&result.inputs, &result.outputs, &result.stops,
                        &result.unknown, &result.electrical})
        canonicalize(*group);
    return result;
}
} // namespace rtlq
