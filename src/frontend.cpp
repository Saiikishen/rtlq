#include "rtlq/frontend.hpp"

#include "slang/analysis/AnalysisManager.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/driver/Driver.h"
#include "netlist/NetlistGraph.hpp"
#include "netlist/VisitAll.hpp"

#include <algorithm>
#include <charconv>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <tuple>
#include <utility>

namespace rtlq {
namespace {
namespace ast = slang::ast;
namespace nl = slang::netlist;
using E = ast::ExpressionKind;
using Dir = ast::ArgumentDirection;
using Bits = std::uint32_t;

Source location(const nl::NetlistGraph& graph, const nl::TextLocation& loc) {
    return {std::string(graph.fileTable.getFilename(loc.fileIndex)), loc.line};
}

std::string driver_kind(nl::NodeKind kind) {
    switch (kind) {
        case nl::NodeKind::Port: return "port";
        case nl::NodeKind::Variable: return "variable";
        case nl::NodeKind::Assignment: return "assignment";
        case nl::NodeKind::State: return "register";
        case nl::NodeKind::Constant: return "constant";
        case nl::NodeKind::Conditional: return "conditional";
        case nl::NodeKind::Operation: return "operation";
        case nl::NodeKind::Case: return "case";
        case nl::NodeKind::Merge: return "merge";
        default: return "unknown";
    }
}

std::string direction(Dir dir) {
    switch (dir) {
        case Dir::In: return "input";
        case Dir::Out: return "output";
        case Dir::InOut: return "inout";
        default: return "ref";
    }
}

// A narrow, independently testable extension to the upstream whole-expression
// connectivity. A run maps source[src + i] to destination[dst + i].
struct Run {
    std::string source;
    Bits src, dst, width;
    std::string operation;
    Source site;
};

struct Signal {
    Bits width{};
    bool input = false;
    bool state = false;
    bool opaque = false;
    std::vector<Run> incoming;
};

bool aligned(const ast::Type& type) {
    if (!type.isSimpleBitVector() || type.isSigned() || !type.hasFixedRange())
        return false;
    const auto range = type.getFixedRange();
    return range.right == 0 && range.left >= 0;
}

std::string name_of(const ast::Expression& expr) {
    if (expr.kind != E::NamedValue || !aligned(*expr.type)) return {};
    return expr.as<ast::NamedValueExpression>().symbol.getHierarchicalPath();
}

std::optional<int32_t> literal(const ast::Expression& expr) {
    const auto& e = expr.unwrapImplicitConversions();
    if (e.kind != E::IntegerLiteral) return {};
    return e.as<ast::IntegerLiteral>().getValue().as<int32_t>();
}

// Capture runs only when the entire RHS is covered. Unsupported expressions
// stay opaque so a partly translated concatenation cannot look complete.
bool flatten(const ast::Expression& input, Bits dst, const Source& site,
             std::string op, std::vector<Run>& out) {
    const auto& expr = input.unwrapImplicitConversions();
    const auto width = expr.type->getBitWidth();
    // Slang preserves the declared indices on a part-select (e.g. [7:4]).
    // Require a zero-based vector only on the base symbol, not the slice.
    if (!width || width != input.type->getBitWidth() ||
        (expr.kind != E::RangeSelect && !aligned(*expr.type)))
        return false;
    if (const auto source = name_of(expr); !source.empty()) {
        out.push_back({source, 0, dst, width, op, site});
        return true;
    }
    if (expr.kind == E::RangeSelect) {
        const auto& sel = expr.as<ast::RangeSelectExpression>();
        if (sel.getSelectionKind() != ast::RangeSelectionKind::Simple) return false;
        auto source = name_of(sel.value());
        auto lo = literal(sel.right()), hi = literal(sel.left());
        if (source.empty() || !lo || !hi || *lo < 0 || *hi < *lo ||
            Bits(*hi) >= sel.value().type->getBitWidth() || Bits(*hi - *lo) + 1 != width)
            return false;
        out.push_back({source, Bits(*lo), dst, width, op, site});
        return true;
    }
    if (expr.kind == E::Concatenation) {
        const auto args = expr.as<ast::ConcatenationExpression>().operands();
        Bits remaining = width;
        for (auto* arg : args) {
            auto w = arg->type->getBitWidth();
            if (w > remaining) return false;
            remaining -= w;
            if (!flatten(*arg, dst + remaining, site, op, out)) return false;
        }
        return remaining == 0;
    }
    if (expr.kind == E::BinaryOp) {
        const auto& bin = expr.as<ast::BinaryExpression>();
        if (bin.op != ast::BinaryOperator::BinaryAnd ||
            bin.left().type->getBitWidth() != width ||
            bin.right().type->getBitWidth() != width)
            return false;
        return flatten(bin.left(), dst, site, "and", out) &&
               flatten(bin.right(), dst, site, "and", out);
    }
    return false;
}

class Extract final : public ast::ASTVisitor<Extract> {
    const slang::SourceManager& sm;
    Report& result;

    Source site(const ast::Expression& expr) const {
        auto loc = expr.sourceRange.start();
        if (!loc.valid()) return {};
        return {std::string(sm.getFileName(loc)), sm.getLineNumber(loc)};
    }

    void bind(const std::string& dst, Bits width, const ast::Expression& rhs,
              const std::string& role) {
        auto& signal = signals[dst];
        signal.width = width;
        std::vector<Run> runs;
        if (!signal.incoming.empty() || rhs.type->getBitWidth() != width ||
            !flatten(rhs, 0, site(rhs), role, runs))
            signal.opaque = true;
        else
            signal.incoming = std::move(runs);
    }

public:
    std::map<std::string, Signal> signals;

    Extract(const slang::SourceManager& manager, Report& report) : sm(manager), result(report) {}

    void handle(const ast::InstanceSymbol& inst) {
        if (inst.body.flags.has(ast::InstanceFlags::Uninstantiated)) return;
        Instance record{inst.getHierarchicalPath(), std::string(inst.getDefinition().name), {}};
        const bool root = record.path == result.top;
        for (const auto* sym : inst.body.getPortList()) {
            if (sym->kind != ast::SymbolKind::Port) continue;
            const auto& port = sym->as<ast::PortSymbol>();
            const auto& type = port.getType();
            record.ports.push_back({std::string(port.name), direction(port.direction),
                                    type.getBitWidth()});
            auto& signal = signals[port.getHierarchicalPath()];
            signal.width = type.getBitWidth();
            signal.input = root && port.direction == Dir::In;
            signal.opaque |= !aligned(type);
        }
        result.instances.push_back(std::move(record));
        if (!root) {
            for (const auto* link : inst.getPortConnections()) {
                if (link->port.kind != ast::SymbolKind::Port) continue;
                const auto& port = link->port.as<ast::PortSymbol>();
                const auto* expr = link->getExpression();
                if (!expr) continue;
                auto path = port.getHierarchicalPath();
                auto width = port.getType().getBitWidth();
                if (port.direction == Dir::In) {
                    bind(path, width, *expr, "input_binding");
                } else if (port.direction == Dir::Out) {
                    // Slang binds an output connection as an assignment to the
                    // actual parent lvalue. Conversions are outside this subset.
                    const auto& lhs = expr->kind == E::Assignment ?
                        expr->as<ast::AssignmentExpression>().left() : *expr;
                    const auto actual = name_of(lhs);
                    if (actual.empty()) continue;
                    auto& parent = signals[actual];
                    parent.width = lhs.type->getBitWidth();
                    if (parent.width != width || !parent.incoming.empty())
                        parent.opaque = true;
                    else
                        parent.incoming.push_back({path, 0, 0, width, "output_binding", site(lhs)});
                }
            }
        }
        visitDefault(inst);
    }

    void handle(const ast::ContinuousAssignSymbol& symbol) {
        const auto& expr = symbol.getAssignment();
        if (expr.kind != E::Assignment) return;
        const auto& assignment = expr.as<ast::AssignmentExpression>();
        const auto& lhs = assignment.left();
        auto dst = name_of(lhs);
        if (!dst.empty())
            bind(dst, lhs.type->getBitWidth(), assignment.right(), "assign");
        else if (const auto* s = lhs.getSymbolReference())
            signals[s->getHierarchicalPath()].opaque = true;
    }
};

std::string label(const std::string& path, Bits bit) {
    return path + "[" + std::to_string(bit) + "]";
}

Trace walk(const std::map<std::string, Signal>& signals, const std::string& path, Bits lane) {
    Trace answer{label(path, lane), {}, {}, {}, {}};
    using Key = std::pair<std::string, Bits>;
    std::deque<Key> queue{{path, lane}};
    std::set<Key> seen;
    while (!queue.empty()) {
        auto current = queue.front();
        queue.pop_front();
        if (!seen.insert(current).second) continue;
        auto& [name, bit] = current;
        auto id = label(name, bit);
        const auto it = signals.find(name);
        if (seen.size() > 4096) {
            answer.unknown.emplace_back("visit_limit");
            break;
        }
        if (it == signals.end() || bit >= it->second.width) {
            answer.unknown.push_back(id);
            continue;
        }
        auto& signal = it->second;
        if (signal.state) {
            answer.stops.push_back(id);
        } else if (signal.opaque) {
            answer.unknown.push_back(id);
        } else if (signal.input) {
            answer.inputs.push_back(id);
        } else {
            bool mapped = false;
            for (auto& run : signal.incoming) {
                if (bit < run.dst || bit - run.dst >= run.width) continue;
                const Bits src_bit = run.src + (bit - run.dst);
                queue.emplace_back(run.source, src_bit);
                answer.steps.push_back({label(run.source, src_bit), id, run.operation, run.site});
                mapped = true;
            }
            if (!mapped) answer.unknown.push_back(id);
        }
    }
    if (answer.inputs.empty() && answer.stops.empty() && answer.unknown.empty())
        answer.unknown.emplace_back("no_terminal");
    std::sort(answer.inputs.begin(), answer.inputs.end());
    return answer;
}

void query(Report& report, const nl::NetlistGraph& graph,
           const Extract& extractor, const std::string& target) {
    std::string name = target;
    std::optional<Bits> select;
    if (!target.empty() && target.back() == ']') {
        auto start = target.rfind('[');
        if (start == std::string::npos) throw TargetError("Malformed bit select");
        name.resize(start);
        Bits bit{};
        auto end = target.data() + target.size() - 1;
        auto [ptr, ec] = std::from_chars(target.data() + start + 1, end, bit);
        if (ec != std::errc{} || ptr != end) throw TargetError("Expected one unsigned bit");
        select = bit;
    }
    auto it = extractor.signals.find(name);
    if (it == extractor.signals.end()) throw TargetError("Unknown signal: " + name);
    auto width = it->second.width;
    if (width == 0 || (select && *select >= width)) throw TargetError("Bit outside signal width");
    if (!select && width > 64) throw TargetError("Select one bit of a bus wider than 64");
    const auto low = select.value_or(0);
    const auto high = select.value_or(width - 1);
    for (const auto& d : graph.getBitDrivers(name, {int32_t(low), int32_t(high)})) {
        auto loc = d.driver->getLocation();
        report.drivers.push_back({driver_kind(d.driver->kind),
            std::string(d.driver->getHierarchicalPath().value_or("")),
            d.bounds.lower(), d.bounds.upper(), loc ? location(graph, *loc) : Source{}});
    }
    // The backend may break equal-range ties by address. Use only public
    // source facts here so identical invocations produce identical JSON.
    auto key = [](const Driver& d) {
        return std::tie(d.low, d.high, d.kind, d.path, d.site.file, d.site.line);
    };
    std::sort(report.drivers.begin(), report.drivers.end(),
              [&](const auto& a, const auto& b) { return key(a) < key(b); });
    for (Bits bit = low; bit <= high; ++bit)
        report.traces.push_back(walk(extractor.signals, name, bit));
}
} // namespace

Report inspect(const std::string& top, const std::vector<std::string>& files,
               const std::string& target) {
    slang::driver::Driver driver;
    driver.addStandardArgs();
    std::vector<const char*> args{"rtlq", "--top", top.c_str()};
    for (const auto& file : files) args.push_back(file.c_str());
    if (!driver.parseCommandLine(int(args.size()), args.data()) ||
        !driver.processOptions() || !driver.parseAllSources())
        throw BuildError("Could not load the requested sources");

    auto comp = driver.createCompilation();
    driver.reportCompilation(*comp, true);
    if (!driver.reportDiagnostics(true)) throw BuildError("Elaboration failed");
    const auto& root = comp->getRoot();
    if (root.topInstances.size() != 1) throw BuildError("Expected one elaborated top");

    Report report;
    report.top = root.topInstances.front()->getHierarchicalPath();
    nl::VisitAll visit;
    root.visit(visit);
    Extract extractor(driver.sourceManager, report);
    root.topInstances.front()->visit(extractor);
    comp->freeze();
    auto analysis = driver.runAnalysis(*comp);
    if (!analysis || !driver.reportDiagnostics(true)) throw BuildError("Analysis failed");

    nl::NetlistGraph graph;
    nl::BuilderOptions opts;
    opts.parallel = false;
    graph.build(*comp, *analysis, opts);
    report.nodes = graph.numNodes();
    report.edges = graph.numEdges();
    for (auto& ptr : graph.filterNodes(nl::NodeKind::State)) {
        auto& reg = ptr->as<nl::State>();
        State state{reg.hierarchicalPath, location(graph, reg.location), {}};
        auto& signal = extractor.signals[state.path];
        signal.state = true;
        signal.width = std::max(signal.width, Bits(reg.bounds.upper() + 1));
        for (const auto& event : graph.getSensitivity(reg)) {
            auto name = event.source->getHierarchicalPath().value_or("?");
            state.events.push_back(std::string(ast::toString(event.edgeKind)) + " " + std::string(name));
        }
        std::sort(state.events.begin(), state.events.end());
        report.states.push_back(std::move(state));
    }
    std::sort(report.states.begin(), report.states.end(), [](const State& a, const State& b) {
        return std::tie(a.path, a.site.file, a.site.line, a.events) <
               std::tie(b.path, b.site.file, b.site.line, b.events);
    });
    if (!target.empty()) query(report, graph, extractor, target);
    return report;
}
} // namespace rtlq
