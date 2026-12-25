#include "rtlq/graph.hpp"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace rtlq;
namespace {
void check(bool test, const char* reason) {
    if (!test) throw std::runtime_error(reason);
}
void reject(GraphSpec spec) {
    try { HardwareGraph graph(std::move(spec)); }
    catch (const BuildError&) { return; }
    throw std::runtime_error("Invalid graph accepted");
}
void test() {
    GraphSpec spec;
    spec.nodes = {{"a", Kind::Input, 2}, {"b", Kind::Signal, 2}, {"z", Kind::Output}};
    spec.edges = {{"sig:a", "sig:b", 0, 0, 2},
                  {"sig:b", "sig:z", 0, 0, 1},
                  {"sig:b", "sig:z", 1, 0, 1}};
    spec.edges.push_back(spec.edges.back());
    HardwareGraph first(spec);
    std::reverse(spec.nodes.begin(), spec.nodes.end());
    std::reverse(spec.edges.begin(), spec.edges.end());
    HardwareGraph second(spec);
    check(first.edges() == second.edges() && second.edges().size() == 3, "Edge canonicalization");
    check(first.nodes()[0].id() == second.nodes()[0].id(), "Insertion order changed ID");
    const auto result = second.trace("z", Direction::Reverse).at(0);
    check(result.inputs == std::vector<std::string>{"a[0]", "a[1]"}, "Lost reconverging bits");
    check(second.trace("sig:a[1]", Direction::Forward).at(0).outputs ==
          std::vector<std::string>{"z[0]"}, "Fanout");
    auto bad = spec;
    bad.nodes.push_back(spec.nodes.front());
    reject(bad);
    bad = spec;
    bad.nodes.front().width = 0;
    reject(bad);
    bad = spec;
    bad.edges.front().from = "sig:missing";
    reject(bad);
    bad = spec;
    bad.edges.front().srcLow = std::numeric_limits<Bit>::max();
    reject(bad);
    bad = spec;
    bad.edges.front().width = 0;
    reject(bad);
    bad = spec;
    bad.edges.front().role = Role::Terminal;
    reject(bad);
    spec.nodes = {{"x", Kind::Signal}, {"y", Kind::Signal}};
    spec.edges = {{"sig:x", "sig:y"}, {"sig:y", "sig:x"}};
    auto cycle = HardwareGraph(spec).trace("x", Direction::Reverse)[0];
    check(cycle.steps.size() == 2 && !cycle.unknown.empty(), "Unterminated combinational loop");
    spec.nodes = {{"a", Kind::Input}, {"q", Kind::Register}, {"r", Kind::Register}};
    spec.edges = {{"sig:a", "sig:q"}, {"sig:q", "sig:r"}};
    HardwareGraph pipeline(spec);
    check(pipeline.trace("a", Direction::Forward, 1)[0].stops ==
          std::vector<std::string>{"r[0]"}, "Forward register budget");
    check(pipeline.trace("r", Direction::Reverse, 1)[0].stops ==
          std::vector<std::string>{"q[0]"}, "Reverse register budget");
    check(pipeline.trace("r", Direction::Reverse, 2)[0].inputs ==
          std::vector<std::string>{"a[0]"}, "Two-register trace");
    spec.nodes = {{"clk", Kind::Input}, {"r", Kind::Register, 10000}};
    spec.edges = {{"sig:clk", "sig:r", 0, 0, 10000, Role::Clock}};
    auto limited = HardwareGraph(spec).trace("clk", Direction::Forward)[0];
    check(limited.unknown == std::vector<std::string>{"visit_limit"}, "Unbounded fanout");
}
} // namespace

int main() {
    try { test(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
