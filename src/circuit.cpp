#include "rtlq/circuit.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string_view>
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

// Validate the complete literal. Keep its original spelling on the device;
// the graph is structural and never interprets the value as a simulated result.
bool validValue(const std::string& literal, bool passive) {
    const char* start = literal.data();
    const auto end = start + literal.size();
    if (start != end && *start == '+') {
        ++start;
        if (start != end && *start == '-') return false;
    }
    double value{};
    auto [suffix, error] = std::from_chars(start, end, value);
    if (error != std::errc{} || !std::isfinite(value) || (passive && value <= 0)) return false;
    auto scale = lower(std::string(suffix, end));
    return scale.empty() || scale == "meg" ||
           (scale.size() == 1 && std::string_view("tgkmunpf").find(scale) != std::string_view::npos);
}

struct Bridge {
    std::string mode, path, net, target;
    Source site;
};
} // namespace

void addCircuit(GraphSpec& spec, const std::string& file) {
    std::ifstream input(file);
    if (!input) throw BuildError("Cannot open circuit: " + file);
    GraphSpec added;
    std::set<std::string> nets, devices, bridges;
    std::vector<Bridge> pending;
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
            if (ended || !(row >> mode >> id >> from >> to) || (row >> extra))
                fail(site, "Expected * rtlq: adc|dac NAME FROM TO before .end");
            mode = lower(mode);
            if (mode != "adc" && mode != "dac") fail(site, "Unknown bridge: " + mode);
            id = name(site, id);
            if (!bridges.insert(id).second) fail(site, "Duplicate bridge: " + id);
            pending.push_back({mode, id, name(site, mode == "adc" ? from : to),
                               mode == "adc" ? to : from, site});
            continue;
        }
        // As in a SPICE deck, line one is the title, even if it resembles a device.
        std::string id, p, n, value, extra;
        if (site.line == 1 || !(row >> id)) continue;
        if (ended) fail(site, "Unexpected content after .end");
        id = lower(id);
        if (id == ".end" && !(row >> extra)) {
            ended = true;
            continue;
        }
        const auto type = id.front();
        const bool source = type == 'v' || type == 'i';
        if (!source && type != 'r' && type != 'c' && type != 'l')
            fail(site, "Unsupported device or directive: " + id);
        if (!(row >> p >> n >> value)) fail(site, "Expected NAME NET+ NET- VALUE");
        if (source && lower(value) == "dc" && !(row >> value)) fail(site, "Missing DC value");
        if ((row >> extra) || !validValue(value, !source)) fail(site, "Invalid value for " + id);
        id = name(site, id);
        if (!devices.insert(id).second) fail(site, "Duplicate device: " + id);
        added.nodes.push_back({id, Kind::Device, 1, false, false,
                               std::string(1, char(type - 'a' + 'A')), value, site});
        auto terminal = [&](const std::string& token, const char* pin) {
            const auto net = name(site, token);
            if (nets.insert(net).second)
                added.nodes.push_back({net, net == "0" ? Kind::Reference : Kind::Net,
                                       1, false, false, {}, {}, site});
            added.edges.push_back({"dev:" + id, "net:" + net, 0, 0, 1, Role::Terminal, pin, site});
        };
        terminal(p, "p");
        terminal(n, "n");
    }
    if (input.bad()) fail(site, "Circuit read failed");
    if (!ended) fail(site, "Missing .end");
    if (devices.empty()) fail(site, "Circuit has no devices");

    std::set<std::pair<std::string, Bit>> driven;
    for (const auto& b : pending) {
        if (!nets.contains(b.net)) fail(b.site, "Unknown electrical net: " + b.net);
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
