#include "rtl_graph.hpp"

#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <utility>

namespace rtlq {
namespace {
using Json = nlohmann::json;

Bit number(const Json& object, const char* key, bool allowZero = false) {
    const auto& field = object.at(key);
    if (!field.is_number_unsigned() || field.get<std::uint64_t>() > std::numeric_limits<Bit>::max() ||
        (!allowZero && field == 0))
        throw BuildError(std::string("Invalid unsigned field: ") + key);
    return field.get<Bit>();
}

Source source(const Json& site) {
    if (site.is_null()) return {};
    auto file = site.at("file").get<std::string>();
    if (file.empty()) throw BuildError("Missing source filename");
    return {std::move(file), number(site, "line")};
}

Kind kind(const Json& value) {
    for (auto k : {Kind::Input, Kind::Output, Kind::Signal, Kind::Register})
        if (value == describe(k)) return k;
    throw BuildError("Expected a digital node kind");
}

Role role(const Json& value, const std::string& op) {
    if (value == "data" && (op == "assign" || op == "and" || op == "nonblocking" ||
                            op == "input_binding" || op == "output_binding"))
        return Role::Data;
    if (value == "control" && op == "enable") return Role::Control;
    if (value == "clock" && (op == "posedge" || op == "negedge")) return Role::Clock;
    throw BuildError("Invalid digital edge role or operation: " + op);
}
} // namespace

GraphSpec readRtlGraph(const std::string& file, std::string& top) {
    std::ifstream input;
    if (file != "-") {
        input.open(file, std::ios::binary);
        if (!input) throw BuildError("Cannot open RTL graph: " + file);
    }
    try {
        const auto doc = Json::parse(file == "-" ? std::cin : static_cast<std::istream&>(input));
        const auto& nodes = doc.at("nodes");
        const auto& edges = doc.at("edges");
        const auto& status = doc.at("status");
        const auto module = doc.at("top").get<std::string>();
        if (doc.at("schema") != "rtlq/phase2" || doc.at("analysis") != "structural" ||
            (status != "ok" && status != "partial") || !nodes.is_array() || !edges.is_array())
            throw BuildError("Expected a Phase 2 structural graph");
        if (module.empty() || module.find_first_of(".: \t\r\n") != std::string::npos ||
            (!top.empty() && top != module))
            throw BuildError("Invalid or mismatched RTL top: " + module);

        GraphSpec spec;
        spec.incomplete = status == "partial";
        spec.nodes.reserve(nodes.size());
        std::map<std::string, const Node*> index;
        const auto prefix = module + ".";
        for (const auto& row : nodes) {
            Node node{row.at("path").get<std::string>(), kind(row.at("kind")), number(row, "width"),
                      row.at("opaque").get<bool>(), row.at("output").get<bool>(), {}, {}, {}};
            if (row.contains("site")) node.site = source(row.at("site"));
            const auto id = node.id();
            if (row.at("id") != id || !node.path.starts_with(prefix) || node.path.back() == '.' ||
                node.path.find("..") != std::string::npos || row.contains("model") || row.contains("value") ||
                (node.opaque && !spec.incomplete) ||
                (node.kind != Kind::Register && node.output != (node.kind == Kind::Output)) ||
                ((node.output || node.kind == Kind::Input) && node.path.find('.', prefix.size()) != std::string::npos))
                throw BuildError("Inconsistent digital node: " + id);
            // reserve() above keeps the node addresses stable until all edges are checked.
            spec.nodes.push_back(std::move(node));
            if (!index.emplace(id, &spec.nodes.back()).second)
                throw BuildError("Duplicate RTL node: " + id);
        }
        auto endpoint = [&](const std::string& id, Bit low, Bit width) -> const Node& {
            auto found = index.find(id);
            if (found == index.end() || low >= found->second->width || width > found->second->width - low)
                throw BuildError("Missing RTL endpoint or invalid lane range: " + id);
            return *found->second;
        };
        for (const auto& row : edges) {
            const auto op = row.at("op").get<std::string>();
            Edge edge{row.at("from").get<std::string>(), row.at("to").get<std::string>(),
                      number(row, "src_low", true), number(row, "dst_low", true), number(row, "width"),
                      role(row.at("role"), op), op, source(row.at("site"))};
            const bool broadcast = edge.role != Role::Data;
            endpoint(edge.from, edge.srcLow, broadcast ? 1 : edge.width);
            const auto& dst = endpoint(edge.to, edge.dstLow, edge.width);
            if (row.at("bidirectional") != false || row.at("broadcast") != broadcast ||
                dst.kind == Kind::Input || dst.opaque ||
                ((broadcast || op == "nonblocking") && dst.kind != Kind::Register))
                throw BuildError("Inconsistent digital edge to " + edge.to);
            spec.edges.push_back(std::move(edge));
        }
        top = module;
        return spec;
    } catch (const Json::exception& e) {
        throw BuildError("Invalid RTL graph " + file + ": " + e.what());
    } catch (const BuildError& e) {
        throw BuildError("Invalid RTL graph " + file + ": " + e.what());
    }
}
} // namespace rtlq
