#include "rtlq/frontend.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <string_view>

namespace {
using Json = nlohmann::json;
constexpr auto usage =
    "rtlq inspect --top MODULE [--target PATH[BIT]] [--json] FILE.sv [MORE.sv ...]";
constexpr auto schema = "rtlq/phase1";

Json source(const rtlq::Source& s) {
    if (s.line == 0) return nullptr;
    return {{"file", s.file}, {"line", s.line}};
}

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
} // namespace

int main(int argc, char** argv) {
    const bool json = std::find(argv + 1, argv + argc, std::string_view("--json")) != argv + argc;
    auto fail = [json](int code, const char* reason, const char* message) {
        if (json)
            std::cout << Json{{"schema",schema},{"status","error"},{"code",reason},
                              {"message",message}}.dump() << '\n';
        else
            std::cerr << message << '\n';
        return code;
    };
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage << '\n';
        return 0;
    }
    if (argc < 2 || std::string_view(argv[1]) != "inspect") return fail(2,"USAGE",usage);
    std::string top, target;
    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--json") continue;
        if (arg == "--top" || arg == "--target") {
            auto& value = arg == "--top" ? top : target;
            if (!value.empty() || ++i >= argc || !*argv[i] || argv[i][0] == '-')
                return fail(2,"USAGE",usage);
            value = argv[i];
        } else if (arg.empty() || arg.front() == '-' || arg.front() == '+' || arg.front() == '@')
            return fail(2,"USAGE",usage);
        else
            files.push_back(arg);
    }
    if (files.empty() || top.empty()) return fail(2,"USAGE",usage);
    try {
        const auto report = rtlq::inspect(top, files, target);
        bool partial = std::any_of(report.traces.begin(), report.traces.end(),
                                   [](const auto& t) { return !t.unknown.empty(); });
        if (json) std::cout << encode(report, target, partial).dump() << '\n';
        else display(report);
        return partial ? 6 : 0;
    } catch (const rtlq::BuildError& e) {
        return fail(3,"BUILD_ERROR",e.what());
    } catch (const rtlq::TargetError& e) {
        return fail(4,"TARGET_ERROR",e.what());
    } catch (const std::exception& e) {
        return fail(7,"INTERNAL_ERROR",e.what());
    }
}
