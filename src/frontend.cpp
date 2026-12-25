#include "rtlq/frontend.hpp"

#include "slang/analysis/AnalysisManager.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/driver/Driver.h"
#include "netlist/NetlistGraph.hpp"
#include "netlist/VisitAll.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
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
    // Control and clock runs broadcast a single source bit to all mapped lanes.
    Role role = Role::Data;
};

struct Signal {
    Bits width{};
    bool input = false;
    bool state = false;
    bool opaque = false;
    std::vector<Run> incoming;
    bool sequential = false;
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
    if (expr.kind == E::ElementSelect) {
        const auto& sel = expr.as<ast::ElementSelectExpression>();
        auto source = name_of(sel.value());
        auto bit = literal(sel.selector());
        if (source.empty() || !bit || *bit < 0 || width != 1 ||
            Bits(*bit) >= sel.value().type->getBitWidth())
            return false;
        out.push_back({source, Bits(*bit), dst, 1, op, site});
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

    void markOpaque(Signal& signal) {
        incomplete = true;
        signal.opaque = true;
        signal.incoming.clear();
        signal.sequential = false;
    }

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
        if (signal.opaque || !signal.incoming.empty() || rhs.type->getBitWidth() != width ||
            !flatten(rhs, 0, site(rhs), role, runs))
            markOpaque(signal);
        else
            signal.incoming = std::move(runs);
    }

    // Stage every write in an always_ff together. A second assignment, an
    // unsupported branch or a partial write invalidates the entire block.
    bool capture(const ast::Statement& stmt, const ast::SignalEventControl& event,
                 const ast::Expression* enable, std::map<std::string, Signal>& pending) {
        if (auto* block = stmt.as_if<ast::BlockStatement>())
            return block->blockKind == ast::StatementBlockKind::Sequential &&
                   capture(block->body, event, enable, pending);
        if (auto* list = stmt.as_if<ast::StatementList>()) {
            for (const auto* child : list->list)
                if (!capture(*child, event, enable, pending)) return false;
            return true;
        }
        if (auto* branch = stmt.as_if<ast::ConditionalStatement>()) {
            if (enable || branch->ifFalse || branch->conditions.size() != 1 ||
                branch->conditions.front().pattern) return false;
            const auto& cond = branch->conditions.front().expr->unwrapImplicitConversions();
            return cond.type->getBitWidth() == 1 && !name_of(cond).empty() &&
                   capture(branch->ifTrue, event, &cond, pending);
        }
        auto* expression = stmt.as_if<ast::ExpressionStatement>();
        if (!expression) return false;
        auto* assign = expression->expr.as_if<ast::AssignmentExpression>();
        if (!assign || !assign->isNonBlocking() || assign->isCompound() || assign->timingControl)
            return false;
        const auto dst = name_of(assign->left());
        const auto width = assign->left().type->getBitWidth();
        if (dst.empty() || pending.contains(dst) || assign->right().type->getBitWidth() != width)
            return false;
        auto& reg = pending[dst];
        reg.width = width;
        reg.sequential = true;
        if (!flatten(assign->right(), 0, site(assign->left()), "nonblocking", reg.incoming))
            return false;
        if (enable)
            reg.incoming.push_back({name_of(*enable), 0, 0, width, "enable", site(*enable), Role::Control});
        const auto edge = event.edge == ast::EdgeKind::PosEdge ? "posedge" : "negedge";
        reg.incoming.push_back({name_of(event.expr), 0, 0, width, edge, site(event.expr), Role::Clock});
        return true;
    }

public:
    std::map<std::string, Signal> signals;
    bool incomplete = false;

    Extract(const slang::SourceManager& manager, Report& report) : sm(manager), result(report) {}

    void handle(const ast::InstanceSymbol& inst) {
        if (inst.body.flags.has(ast::InstanceFlags::Uninstantiated)) return;
        Instance record{inst.getHierarchicalPath(), std::string(inst.getDefinition().name), {}};
        const bool root = record.path == result.top;
        for (const auto* sym : inst.body.getPortList()) {
            if (sym->kind != ast::SymbolKind::Port) {
                incomplete = true;
                continue;
            }
            const auto& port = sym->as<ast::PortSymbol>();
            const auto& type = port.getType();
            record.ports.push_back({std::string(port.name), direction(port.direction),
                                    type.getBitWidth()});
            auto& signal = signals[port.getHierarchicalPath()];
            signal.width = type.getBitWidth();
            signal.input = root && port.direction == Dir::In;
            if (!aligned(type) || (port.direction != Dir::In && port.direction != Dir::Out))
                markOpaque(signal);
        }
        result.instances.push_back(std::move(record));
        if (!root) {
            for (const auto* link : inst.getPortConnections()) {
                if (link->port.kind != ast::SymbolKind::Port) {
                    incomplete = true;
                    continue;
                }
                const auto& port = link->port.as<ast::PortSymbol>();
                const auto* expr = link->getExpression();
                auto path = port.getHierarchicalPath();
                if (!expr) {
                    incomplete = true;
                    if (port.direction == Dir::In) markOpaque(signals[path]);
                    continue;
                }
                auto width = port.getType().getBitWidth();
                if (port.direction == Dir::In) {
                    bind(path, width, *expr, "input_binding");
                } else if (port.direction == Dir::Out) {
                    // Slang binds an output connection as an assignment to the
                    // actual parent lvalue. Conversions are outside this subset.
                    const auto& lhs = expr->kind == E::Assignment ?
                        expr->as<ast::AssignmentExpression>().left() : *expr;
                    const auto actual = name_of(lhs);
                    if (actual.empty()) {
                        incomplete = true;
                        continue;
                    }
                    auto& parent = signals[actual];
                    parent.width = lhs.type->getBitWidth();
                    if (parent.opaque || parent.width != width || !parent.incoming.empty())
                        markOpaque(parent);
                    else
                        parent.incoming.push_back({path, 0, 0, width, "output_binding", site(lhs)});
                }
            }
        }
        visitDefault(inst);
    }

    void handle(const ast::ContinuousAssignSymbol& symbol) {
        const auto& expr = symbol.getAssignment();
        if (expr.kind != E::Assignment) {
            incomplete = true;
            return;
        }
        const auto& assignment = expr.as<ast::AssignmentExpression>();
        const auto& lhs = assignment.left();
        auto dst = name_of(lhs);
        if (!dst.empty())
            bind(dst, lhs.type->getBitWidth(), assignment.right(), "assign");
        else {
            incomplete = true;
            if (const auto* s = lhs.getSymbolReference())
                markOpaque(signals[s->getHierarchicalPath()]);
        }
    }

    void handle(const ast::ProceduralBlockSymbol& block) {
        auto* timed = block.getBody().as_if<ast::TimedStatement>();
        auto* event = timed ? timed->timing.as_if<ast::SignalEventControl>() : nullptr;
        std::map<std::string, Signal> pending;
        if (block.procedureKind != ast::ProceduralBlockKind::AlwaysFF || !event ||
            event->iffCondition || (event->edge != ast::EdgeKind::PosEdge &&
                                    event->edge != ast::EdgeKind::NegEdge) ||
            event->expr.type->getBitWidth() != 1 || name_of(event->expr).empty() ||
            !capture(timed->stmt, *event, nullptr, pending) || pending.empty()) {
            incomplete = true;
            return;
        }
        for (auto& [path, reg] : pending) {
            auto& signal = signals[path];
            if (signal.input || signal.opaque || !signal.incoming.empty())
                markOpaque(signal);
            else
                signal = std::move(reg);
        }
    }
};

// Keep the Slang-dependent part confined to extraction. Only owned values and
// typed paths enter the graph. Output registers retain both roles.
GraphSpec project(const Extract& extracted, const Report& report) {
    std::set<std::string> outputs;
    for (const auto& instance : report.instances)
        if (instance.path == report.top)
            for (const auto& port : instance.ports)
                if (port.direction == "output") outputs.insert(instance.path + "." + port.name);

    GraphSpec spec;
    spec.incomplete = extracted.incomplete;
    for (const auto& [path, signal] : extracted.signals) {
        if (!signal.width || path.empty()) {
            spec.incomplete = true;
            continue;
        }
        const bool state = signal.state || signal.sequential;
        const bool output = outputs.contains(path);
        const Kind kind = state ? Kind::Register : signal.input ? Kind::Input :
                          output ? Kind::Output : Kind::Signal;
        const bool undriven = !signal.input && signal.incoming.empty();
        bool opaque = signal.opaque || undriven || (state && !signal.sequential);
        for (const auto& run : signal.incoming) {
            auto src = extracted.signals.find(run.source);
            if (src == extracted.signals.end() || !src->second.width) opaque = true;
        }
        spec.nodes.push_back({path, kind, signal.width, opaque, output, {}, {}, {}});
        if (opaque) continue;
        for (const auto& run : signal.incoming)
            spec.edges.push_back({"sig:" + run.source, "sig:" + path, run.src, run.dst,
                                  run.width, run.role, run.operation, run.site});
    }
    return spec;
}

void query(Report& report, const nl::NetlistGraph& graph,
           const HardwareGraph& hardware, const std::string& target) {
    const auto [id, low, high] = hardware.select(target);
    const auto name = id.substr(4);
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
    report.traces = hardware.trace(target, Direction::Reverse);
}

GraphSpec compile(const std::string& top, const std::vector<std::string>& files,
                  Report& report, const std::string& target) {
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
    auto spec = project(extractor, report);
    if (!target.empty()) {
        query(report, graph, HardwareGraph(std::move(spec)), target);
        return {};
    }
    return spec;
}
} // namespace

GraphSpec elaborate(const std::string& top, const std::vector<std::string>& files) {
    Report report;
    return compile(top, files, report, {});
}

Report inspect(const std::string& top, const std::vector<std::string>& files,
               const std::string& target) {
    Report report;
    compile(top, files, report, target);
    return report;
}
} // namespace rtlq
