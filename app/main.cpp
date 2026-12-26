#include "rtlq/frontend.hpp"
#include "rtlq/circuit.hpp"
#include "dc_command.hpp"
#include "rtl_graph.hpp"
#include "wave_command.hpp"
#include <charconv>
#include <utility>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <string_view>

namespace {
using Json = nlohmann::json;
constexpr auto usage =
#ifndef RTLQ_ANALOG_ONLY
    "rtlq inspect --top MODULE [--target PATH[BIT]] [--json] FILE.sv ...\n"
    "RTL input: --top MODULE FILE.sv ... or --rtl-graph FILE.json (use - for stdin)\n"
#else
    "RTL input for rtlq-analog: --rtl-graph FILE.json (use - for stdin)\n"
#endif
    "rtlq graph [RTL input] [--circuit FILE.cir] [--json]\n"
    "rtlq trace --direction forward|reverse --target NODE [--through-state N]\n"
    "           [RTL input] [--circuit FILE.cir] [--json]\n"
    "rtlq dc --circuit FILE.cir [RTL input] [--adc NAME=THRESHOLD]\n"
    "        [--dac NAME=LOW,HIGH] [--set BIT=0|1] [--json]\n"
    "rtlq ac --circuit FILE.cir [RTL input] --source DEVICE --target NODE\n"
    "        --start HZ --stop HZ [--points COUNT] [--json|--csv|--svg]\n"
    "rtlq tran --circuit FILE.cir [RTL input] --source DEVICE --to VALUE\n"
    "          --step SEC --stop SEC [--delay SEC] [--width SEC] --target NODE ...\n"
    "          [--adc NAME=THRESHOLD] [--dac NAME=LOW,HIGH] [--set BIT=0|1] [--json|--csv|--svg]";
constexpr auto schema = "rtlq/phase1";
constexpr auto graphSchema = "rtlq/phase2";

Json source(const rtlq::Source& s) {
    if (s.line == 0) return nullptr;
    return {{"file", s.file}, {"line", s.line}};
}

#ifndef RTLQ_ANALOG_ONLY
Json encode(const rtlq::Report& r, const std::string& target, bool partial) {
    Json result{{"schema", schema}, {"status", partial ? "partial" : "ok"},
                {"top", r.top}, {"target", target},
                {"netlist", {{"nodes", r.nodes}, {"edges", r.edges}}},
                {"instances", Json::array()}, {"registers", Json::array()},
                {"netlist_drivers", Json::array()}, {"traces", Json::array()}};
    for (const auto& i : r.instances) {
        auto ports = Json::array();
        for (const auto& p : i.ports)
            ports.push_back({{"name",p.name},{"direction",p.direction},{"width",p.width}});
        result["instances"].push_back({{"path",i.path},{"module",i.definition},{"ports",ports}});
    }
    for (const auto& s : r.states)
        result["registers"].push_back({{"path",s.path},{"events",s.events},{"site",source(s.site)}});
    for (const auto& d : r.drivers)
        result["netlist_drivers"].push_back({{"path",d.path},{"kind",d.kind},
            {"low",d.low},{"high",d.high},{"site",source(d.site)}});
    for (const auto& t : r.traces) {
        auto steps = Json::array();
        for (const auto& s : t.steps)
            steps.push_back({{"from",s.from},{"to",s.to},{"op",s.operation},{"site",source(s.site)}});
        result["traces"].push_back({{"target",t.target},{"inputs",t.inputs},
            {"state_stops",t.stops},{"unknown",t.unknown},{"steps",steps}});
    }
    return result;
}

void display(const rtlq::Report& r) {
    std::cout << r.top << " | " << r.nodes << " nodes, " << r.edges << " edges\n";
    for (const auto& i : r.instances) {
        std::cout << i.path << " (" << i.definition << ")\n";
        for (const auto& p : i.ports)
            std::cout << "  " << p.direction << " " << p.name << " (" << p.width << " bits)\n";
    }
    for (const auto& s : r.states) {
        std::cout << "register " << s.path;
        for (const auto& e : s.events) std::cout << " @ " << e;
        std::cout << '\n';
    }
    for (const auto& d : r.drivers)
        std::cout << "driver [" << d.high << ':' << d.low << "] " << d.kind << ' '
                  << d.path << " " << d.site.file << ':' << d.site.line << '\n';
    for (const auto& t : r.traces) {
        std::cout << t.target << " <-";
        for (const auto& s : t.inputs) std::cout << ' ' << s;
        for (const auto& s : t.stops) std::cout << " state(" << s << ')';
        for (const auto& s : t.unknown) std::cout << " unknown(" << s << ')';
        std::cout << '\n';
    }
}

#endif
Json encode(const rtlq::HardwareGraph& graph, const std::string& top) {
    Json result{{"schema", graphSchema}, {"top", top}, {"analysis", "structural"},
                {"status", graph.incomplete() ? "partial" : "ok"},
                {"nodes", Json::array()}, {"edges", Json::array()}};
    for (const auto& n : graph.nodes()) {
        Json node{{"id", n.id()}, {"path", n.path}, {"kind", describe(n.kind)},
                  {"width", n.width}, {"opaque", n.opaque}, {"output", n.output}};
        if (!n.model.empty()) node["model"] = n.model;
        if (!n.value.empty()) node["value"] = n.value;
        if (n.site.line) node["site"] = source(n.site);
        result["nodes"].push_back(std::move(node));
    }
    for (const auto& e : graph.edges()) {
        result["edges"].push_back({{"from", e.from}, {"to", e.to}, {"role", describe(e.role)},
            {"op", e.operation}, {"src_low", e.srcLow}, {"dst_low", e.dstLow}, {"width", e.width},
            {"bidirectional", e.role == rtlq::Role::Terminal},
            {"broadcast", e.role == rtlq::Role::Control || e.role == rtlq::Role::Clock},
            {"site", source(e.site)}});
    }
    return result;
}

Json encode(const std::vector<rtlq::Trace>& traces, const std::string& top,
            const std::string& direction, unsigned throughState) {
    Json result{{"schema", graphSchema}, {"top", top}, {"status", "ok"},
                {"analysis", "structural"}, {"direction", direction},
                {"through_state", throughState}, {"traces", Json::array()}};
    for (const auto& t : traces) {
        if (!t.unknown.empty()) result["status"] = "partial";
        auto steps = Json::array();
        for (const auto& s : t.steps)
            steps.push_back({{"from", s.from}, {"to", s.to}, {"role", describe(s.role)},
                             {"from_id", s.fromId}, {"to_id", s.toId},
                             {"state_depth", s.stateDepth}, {"op", s.operation}, {"site", source(s.site)}});
        result["traces"].push_back({{"target", t.target}, {"target_id", t.targetId}, {"inputs", t.inputs},
            {"outputs", t.outputs}, {"state_stops", t.stops}, {"unknown", t.unknown},
            {"electrical", t.electrical}, {"steps", std::move(steps)}});
    }
    return result;
}

void display(const rtlq::HardwareGraph& graph) {
    std::cout << graph.nodes().size() << " nodes, " << graph.edges().size() << " edges";
    if (graph.incomplete()) std::cout << " (partial)";
    std::cout << '\n';
    for (const auto& n : graph.nodes())
        std::cout << n.id() << " " << describe(n.kind) << " (" << n.width << ") "
                  << n.model << " " << n.value << '\n';
    for (const auto& e : graph.edges())
        std::cout << e.from << "[" << e.srcLow << "] "
                  << (e.role == rtlq::Role::Terminal ? "<-> " : "-> ") << e.to
                  << "[" << e.dstLow << "] width=" << e.width << " "
                  << describe(e.role) << " " << e.operation << '\n';
}

void display(const std::vector<rtlq::Trace>& traces, const std::string& direction) {
    for (const auto& t : traces) {
        std::cout << t.target << " (" << direction << ")\n";
        auto group = [](const char* name, const std::vector<std::string>& entries) {
            if (entries.empty()) return;
            std::cout << "  " << name;
            for (const auto& entry : entries) std::cout << ' ' << entry;
            std::cout << '\n';
        };
        group("inputs", t.inputs);
        group("outputs", t.outputs);
        group("state stops", t.stops);
        group("electrical", t.electrical);
        group("unknown", t.unknown);
        if (t.steps.empty() && t.unknown.empty()) std::cout << "  no further steps\n";
        for (const auto& s : t.steps) {
            std::cout << "  " << s.from << (s.role == rtlq::Role::Terminal ? " <-> " : " -> ")
                      << s.to << " (" << describe(s.role);
            if (s.operation != describe(s.role)) std::cout << " " << s.operation;
            std::cout << ") " << s.site.file << ':' << s.site.line << '\n';
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    const bool json = std::find(argv + 1, argv + argc, std::string_view("--json")) != argv + argc;
    const std::string_view command = argc > 1 ? argv[1] : "";
    const bool legacy = command == "inspect";
    const bool dc = command == "dc";
    const bool tran = command == "tran";
    const bool wave = command == "ac" || tran;
    const auto responseSchema = legacy ? schema : dc ? rtlq::dcSchema : wave ? rtlq::waveSchema : graphSchema;
    auto fail = [json, responseSchema](int code, const char* reason, const char* message) {
        if (json)
            std::cout << Json{{"schema",responseSchema},{"status","error"},{"code",reason},
                              {"message",message}}.dump() << '\n';
        else
            std::cerr << message << '\n';
        return code;
    };
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage << '\n';
        return 0;
    }
    const bool trace = command == "trace";
    if (!legacy && !trace && !dc && !wave && command != "graph") return fail(2,"USAGE",usage);
    rtlq::WaveCommand analysis(command == "ac", json);
    std::string top, target, circuit, direction, budget, snapshot;
    rtlq::Bias bias;
    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--json") continue;
        if (wave) {
            try { if (analysis.consume(arg, i, argc, argv)) continue; }
            catch (const std::invalid_argument& e) { return fail(2, "USAGE", e.what()); }
        }
        if ((dc || tran) && (arg == "--adc" || arg == "--dac" || arg == "--set")) {
            if (++i >= argc || argv[i][0] == '-') return fail(2,"USAGE",usage);
            try { rtlq::addBias(bias, arg, argv[i]); }
            catch (const std::invalid_argument& e) { return fail(2, "USAGE", e.what()); }
            continue;
        }
        if (arg == "--top" || (arg == "--target" && (legacy || trace)) ||
            (!legacy && (arg == "--circuit" || arg == "--rtl-graph")) ||
            (trace && (arg == "--direction" || arg == "--through-state"))) {
            auto& value = arg == "--top" ? top : arg == "--target" ? target :
                          arg == "--rtl-graph" ? snapshot :
                          arg == "--circuit" ? circuit : arg == "--direction" ? direction : budget;
            if (!value.empty() || ++i >= argc || !*argv[i] ||
                (argv[i][0] == '-' && !(arg == "--rtl-graph" && std::string_view(argv[i]) == "-")))
                return fail(2,"USAGE",usage);
            value = argv[i];
        } else if (arg.empty() || arg.front() == '-' || arg.front() == '+' || arg.front() == '@')
            return fail(2,"USAGE",usage);
        else
            files.push_back(arg);
    }
    if (files.empty() != top.empty() || (!snapshot.empty() && !files.empty()) ||
        (files.empty() && snapshot.empty() && circuit.empty()) || ((dc || wave) && circuit.empty()))
        return fail(2,"USAGE",usage);
#ifdef RTLQ_ANALOG_ONLY
    if (legacy || !files.empty())
        return fail(2, "USAGE", "This build accepts --rtl-graph snapshots. Use the full build for SystemVerilog.");
#endif
    if (trace && (target.empty() || (direction != "forward" && direction != "reverse")))
        return fail(2,"USAGE",usage);
    unsigned throughState = 0;
    if (!budget.empty()) {
        const auto end = budget.data() + budget.size();
        auto [ptr, ec] = std::from_chars(budget.data(), end, throughState);
        if (ptr != end || ec != std::errc{}) return fail(2, "USAGE", usage);
    }
    try {
        if (!legacy) {
            rtlq::GraphSpec spec;
            if (!snapshot.empty()) spec = rtlq::readRtlGraph(snapshot, top);
#ifndef RTLQ_ANALOG_ONLY
            if (!files.empty()) spec = rtlq::elaborate(top, files);
#endif
            if (!circuit.empty()) rtlq::addCircuit(spec, circuit);
            const rtlq::HardwareGraph graph(std::move(spec));
            if (wave) {
                analysis.run(graph, bias, top);
                return 0;
            }
            if (dc) {
                const auto point = rtlq::operatingPoint(graph, bias);
                rtlq::printDc(point, bias, top, json);
                return 0;
            }
            if (!trace) {
                if (json) std::cout << encode(graph, top).dump() << '\n';
                else display(graph);
                return graph.incomplete() ? 6 : 0;
            }
            const auto dir = direction == "forward" ? rtlq::Direction::Forward : rtlq::Direction::Reverse;
            const auto rows = graph.trace(target, dir, throughState);
            if (json) std::cout << encode(rows, top, direction, throughState).dump() << '\n';
            else display(rows, direction);
            return std::any_of(rows.begin(), rows.end(),
                               [](const auto& t) { return !t.unknown.empty(); }) ? 6 : 0;
        }
#ifndef RTLQ_ANALOG_ONLY
        const auto report = rtlq::inspect(top, files, target);
        bool partial = std::any_of(report.traces.begin(), report.traces.end(),
                                   [](const auto& t) { return !t.unknown.empty(); });
        if (json) std::cout << encode(report, target, partial).dump() << '\n';
        else display(report);
        return partial ? 6 : 0;
#endif
    } catch (const rtlq::BuildError& e) {
        return fail(3,"BUILD_ERROR",e.what());
    } catch (const rtlq::TargetError& e) {
        return fail(4,"TARGET_ERROR",e.what());
    } catch (const rtlq::DcError& e) {
        return fail(5, dc ? "DC_ERROR" : tran ? "TRAN_ERROR" : "AC_ERROR", e.what());
    } catch (const std::invalid_argument& e) {
        return fail(2,"USAGE",e.what());
    } catch (const std::exception& e) {
        return fail(7,"INTERNAL_ERROR",e.what());
    }
}
