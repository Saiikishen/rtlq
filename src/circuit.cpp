#include "rtlq/circuit.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace rtlq {
namespace {
[[noreturn]] void fail(const Source& site, const std::string& message) {
    throw BuildError(site.file + ":" + std::to_string(site.line) + ": " + message);
}

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

std::string name(const Source& site, const std::string& token) {
    auto path = lower(token);
    if (path.empty() || path.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.+-$")
                            != std::string::npos)
        fail(site, "Invalid circuit name: " + token);
    return path;
}

} // namespace

double parseSpiceValue(const std::string& literal) {
    static const std::map<std::string, double> scales{
        {"", 1}, {"t", 1e12}, {"g", 1e9}, {"meg", 1e6}, {"k", 1e3},
        {"m", 1e-3}, {"u", 1e-6}, {"n", 1e-9}, {"p", 1e-12}, {"f", 1e-15}};
    const char* start = literal.data();
    const auto end = start + literal.size();
    if (start != end && *start == '+') {
        ++start;
        if (start != end && *start == '-') throw BuildError("Invalid SPICE value: " + literal);
    }
    double value{};
    auto [suffix, error] = std::from_chars(start, end, value);
    const auto scale = scales.find(lower(std::string(suffix, end)));
    if (error != std::errc{} || !std::isfinite(value) || scale == scales.end())
        throw BuildError("Invalid SPICE value: " + literal);
    const double scaled = value * scale->second;
    if (!std::isfinite(scaled) || (value != 0 && scaled == 0))
        throw BuildError("SPICE value out of range: " + literal);
    return scaled;
}

namespace {
using Parameters = std::map<std::string, std::string>;

struct Pins {
    std::vector<std::string> nets;
    Parameters params;
};

struct Device {
    std::string id, p, n, value;
    Source site;
};

struct Instance {
    std::string id, cell;
    Pins actual;
    Source site;
};

struct Cell {
    Pins formal;
    std::set<std::string> names;
    std::vector<Device> devices;
    std::vector<Instance> instances;
};

struct Bridge {
    std::string mode, path, net, target;
    Source site;
};

struct Deck {
    Cell top;
    std::map<std::string, Cell> cells;
    std::vector<Bridge> bridges;
};

// The only substitution admitted is one entire {name} token. References on
// an X line use the enclosing instance's values, never its sibling overrides.
const std::string& bindValue(const Source& site, const std::string& token,
                             const Parameters& params) {
    if (!token.starts_with('{')) return token;
    if (!token.ends_with('}')) fail(site, "Expected {parameter}: " + token);
    auto it = params.find(name(site, token.substr(1, token.size() - 2)));
    if (it == params.end()) fail(site, "Unknown parameter: " + token);
    return it->second;
}

double valueAt(const Source& site, const std::string& token) {
    try {
        return parseSpiceValue(token);
    } catch (const BuildError& error) {
        fail(site, error.what());
    }
}

// Both .subckt and X use positional names followed by optional params: and
// space-separated key=value assignments. The final X name selects the cell.
Pins readPins(const Source& site, std::istream& row, const Parameters& enclosing) {
    Pins pins;
    bool assignments = false;
    std::string token;
    while (row >> token) {
        const auto pos = token.find('=');
        if (!assignments && lower(token) == "params:") {
            assignments = true;
        } else if (!assignments && pos == std::string::npos) {
            pins.nets.push_back(name(site, token));
        } else {
            assignments = true;
            if (pos == std::string::npos || pos == 0 || pos + 1 == token.size())
                fail(site, "Expected parameter NAME=VALUE: " + token);
            const auto key = name(site, token.substr(0, pos));
            const auto value = token.substr(pos + 1);
            valueAt(site, bindValue(site, value, enclosing));
            if (!pins.params.emplace(key, value).second)
                fail(site, "Duplicate parameter: " + key);
        }
    }
    if (assignments && pins.params.empty()) fail(site, "Missing parameter after params:");
    return pins;
}

Deck readDeck(const std::string& file) {
    std::ifstream input(file);
    if (!input) throw BuildError("Cannot open circuit: " + file);
    Deck deck;
    Cell* current = &deck.top;
    std::string cellName;
    std::set<std::string> bridges;
    Source site{file, 0};
    bool ended = false;
    std::string line;
    while (std::getline(input, line)) {
        ++site.line;
        std::istringstream row(line);
        row >> std::ws;
        if (row.peek() == '*') {
            row.get();
            std::string tag, mode, id, from, to, extra;
            if (!(row >> tag) || lower(tag) != "rtlq:") continue;
            if (current != &deck.top) fail(site, "Bridge annotations must be at the top level");
            if (ended || !(row >> mode >> id >> from >> to) || (row >> extra))
                fail(site, "Expected * rtlq: adc|dac NAME FROM TO before .end");
            mode = lower(mode);
            if (mode != "adc" && mode != "dac") fail(site, "Unknown bridge: " + mode);
            id = name(site, id);
            if (!bridges.insert(id).second) fail(site, "Duplicate bridge: " + id);
            deck.bridges.push_back({mode, id, lower(mode == "adc" ? from : to),
                                    mode == "adc" ? to : from, site});
            continue;
        }
        // As in a SPICE deck, line one is the title, even if it resembles a device.
        std::string id, p, n, value, extra;
        if (site.line == 1 || !(row >> id)) continue;
        if (ended) fail(site, "Unexpected content after .end");
        id = lower(id);
        if (id == ".end" && !(row >> extra)) {
            if (current != &deck.top) fail(site, "Missing .ends for " + cellName);
            ended = true;
            continue;
        }
        if (id == ".subckt") {
            if (current != &deck.top) fail(site, "Nested .subckt definition");
            if (!(row >> cellName)) fail(site, "Missing .subckt name");
            cellName = name(site, cellName);
            auto [it, inserted] = deck.cells.try_emplace(cellName);
            if (!inserted) fail(site, "Duplicate .subckt: " + cellName);
            current = &it->second;
            current->formal = readPins(site, row, {});
            if (current->formal.nets.empty()) fail(site, "Expected .subckt ports");
            std::set<std::string> ports;
            for (const auto& port : current->formal.nets)
                if (port == "0" || !ports.insert(port).second)
                    fail(site, "Invalid or duplicate .subckt port: " + port);
            continue;
        }
        if (id == ".ends") {
            if (current == &deck.top) fail(site, "Unexpected .ends");
            if ((row >> extra) && (lower(extra) != cellName || (row >> extra)))
                fail(site, "Expected .ends " + cellName);
            current = &deck.top;
            continue;
        }
        const auto type = id.front();
        id = name(site, id);
        if (!current->names.insert(id).second) fail(site, "Duplicate device or instance: " + id);
        if (type == 'x') {
            auto pins = readPins(site, row, current->formal.params);
            if (pins.nets.size() < 2) fail(site, "Expected XNAME NET ... SUBCKT");
            auto cell = pins.nets.back();
            pins.nets.pop_back();
            current->instances.push_back({id, cell, std::move(pins), site});
            continue;
        }
        const bool source = type == 'v' || type == 'i';
        if (!source && type != 'r' && type != 'c' && type != 'l')
            fail(site, "Unsupported device or directive: " + id);
        if (!(row >> p >> n >> value)) fail(site, "Expected NAME NET+ NET- VALUE");
        if (source && lower(value) == "dc" && !(row >> value)) fail(site, "Missing DC value");
        if (row >> extra) fail(site, "Unexpected field for " + id);
        const auto& literal = bindValue(site, value, current->formal.params);
        if (valueAt(site, literal) <= 0 && !source && !value.starts_with('{'))
            fail(site, "Expected positive value for " + id);
        current->devices.push_back({id, name(site, p), name(site, n), value, site});
    }
    if (input.bad()) fail(site, "Circuit read failed");
    if (current != &deck.top) fail(site, "Missing .ends for " + cellName);
    if (!ended) fail(site, "Missing .end");
    return deck;
}

struct Size {
    unsigned levels = 0;
    std::size_t elements = 0;
};

// Check the expanded size before allocating any nodes. Zero levels marks an
// active definition on the recursion stack. Reuse the size for repeated calls.
Size checkCalls(const Deck& deck, const Cell& cell, std::map<std::string, Size>& sizes,
                unsigned depth = 0) {
    constexpr unsigned maxDepth = 32;
    constexpr std::size_t maxElements = 100000;
    constexpr auto tooLarge = "Circuit expansion exceeds 100000 devices and instances";
    Size result{1, cell.devices.size()};
    if (result.elements > maxElements) fail(cell.devices[maxElements].site, tooLarge);
    for (const auto& x : cell.instances) {
        const auto it = deck.cells.find(x.cell);
        if (it == deck.cells.end()) fail(x.site, "Unknown .subckt: " + x.cell);
        const auto& child = it->second;
        if (child.formal.nets.size() != x.actual.nets.size())
            fail(x.site, "Wrong port count for " + x.id + " (" + x.cell + ")");
        for (const auto& param : x.actual.params)
            if (!child.formal.params.contains(param.first))
                fail(x.site, "Unknown parameter for " + x.cell + ": " + param.first);
        if (depth >= maxDepth) fail(x.site, "Instance nesting exceeds 32 levels");
        auto [cached, fresh] = sizes.try_emplace(x.cell);
        if (fresh) cached->second = checkCalls(deck, child, sizes, depth + 1);
        const auto& size = cached->second;
        if (!size.levels) fail(x.site, "Recursive .subckt: " + x.cell);
        if (depth + size.levels > maxDepth) fail(x.site, "Instance nesting exceeds 32 levels");
        result.levels = std::max(result.levels, 1 + size.levels);
        result.elements += 1 + size.elements;
        if (result.elements > maxElements) fail(x.site, tooLarge);
    }
    return result;
}

struct Expansion {
    const Deck& deck;
    GraphSpec graph;
    std::set<std::string> nets;

    void expand(const Cell& cell, const std::string& prefix, const Parameters& params,
                const std::map<std::string, std::string>& ports) {
        auto netPath = [&](const std::string& token) {
            if (token == "0") return token;
            auto it = ports.find(token);
            return it == ports.end() ? prefix + token : it->second;
        };
        for (const auto& device : cell.devices) {
            const auto& site = device.site;
            const auto id = prefix + device.id;
            const char type = device.id.front();
            const auto& value = bindValue(site, device.value, params);
            if (device.value.starts_with('{') && type != 'v' && type != 'i' && valueAt(site, value) <= 0)
                fail(site, "Expected positive value for " + id);
            graph.nodes.push_back({id, Kind::Device, 1, false, false,
                                   std::string(1, char(type - 'a' + 'A')), value, site});
            auto terminal = [&](const std::string& token, const char* pin) {
                const auto net = netPath(token);
                if (nets.insert(net).second)
                    graph.nodes.push_back({net, net == "0" ? Kind::Reference : Kind::Net,
                                           1, false, false, {}, {}, site});
                graph.edges.push_back({"dev:" + id, "net:" + net, 0, 0, 1, Role::Terminal, pin, site});
            };
            terminal(device.p, "p");
            terminal(device.n, "n");
        }
        for (const auto& x : cell.instances) {
            const auto& child = deck.cells.at(x.cell);
            std::map<std::string, std::string> pins;
            for (std::size_t i = 0; i < x.actual.nets.size(); ++i)
                pins.emplace(child.formal.nets[i], netPath(x.actual.nets[i]));
            auto values = child.formal.params;
            for (const auto& [key, value] : x.actual.params)
                values.at(key) = bindValue(x.site, value, params);
            expand(child, prefix + x.id + "/", values, pins);
        }
    }
};
} // namespace

void addCircuit(GraphSpec& spec, const std::string& file) {
    const auto deck = readDeck(file);
    std::map<std::string, Size> sizes;
    checkCalls(deck, deck.top, sizes);
    for (const auto& [name, cell] : deck.cells)
        if (!sizes.contains(name)) checkCalls(deck, cell, sizes);

    Expansion expansion{deck, {}, {}};
    expansion.expand(deck.top, {}, {}, {});
    auto& added = expansion.graph;
    if (added.nodes.empty()) throw BuildError(file + ": Circuit has no devices");

    std::set<std::pair<std::string, Bit>> driven;
    for (const auto& b : deck.bridges) {
        if (!expansion.nets.contains(b.net)) fail(b.site, "Unknown electrical net: " + b.net);
        if (b.net == "0") fail(b.site, "A bridge cannot use the reference net");
        Selection selection;
        try {
            selection = resolve(b.target, spec.nodes);
        } catch (const TargetError& e) {
            fail(b.site, e.what());
        }
        auto port = std::find_if(spec.nodes.begin(), spec.nodes.end(),
                                 [&](const Node& node) { return node.id() == selection.id; });
        const bool adc = b.mode == "adc";
        if (port == spec.nodes.end() || port->opaque || selection.low != selection.high ||
            (adc ? port->kind != Kind::Input : !(port->output || port->kind == Kind::Output)))
            fail(b.site, "Expected one " + std::string(adc ? "input" : "output") + " bit: " + b.target);
        if (adc && !driven.emplace(selection.id, selection.low).second)
            fail(b.site, "Conflicting ADC drivers: " + b.target);

        added.nodes.push_back({b.path, Kind::Bridge, 1, false, false, b.mode, {}, b.site});
        const auto id = "bridge:" + b.path;
        const auto net = "net:" + b.net;
        const auto role = adc ? Role::Adc : Role::Dac;
        added.edges.push_back({adc ? net : selection.id, id, adc ? 0 : selection.low, 0, 1,
                               role, b.mode, b.site});
        added.edges.push_back({id, adc ? selection.id : net, 0, adc ? selection.low : 0, 1,
                               role, b.mode, b.site});
    }

    spec.nodes.insert(spec.nodes.end(), std::make_move_iterator(added.nodes.begin()),
                      std::make_move_iterator(added.nodes.end()));
    spec.edges.insert(spec.edges.end(), std::make_move_iterator(added.edges.begin()),
                      std::make_move_iterator(added.edges.end()));
}
} // namespace rtlq
