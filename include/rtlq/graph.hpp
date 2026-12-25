#pragma once
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace rtlq {
struct BuildError : std::runtime_error { using std::runtime_error::runtime_error; };
struct TargetError : std::runtime_error { using std::runtime_error::runtime_error; };

using Bit = std::uint32_t;
enum class Direction { Forward, Reverse };
enum class Kind { Input, Output, Signal, Register, Net, Reference, Device, Bridge };
enum class Role { Data, Control, Clock, Terminal, Adc, Dac };
const char* describe(Kind);
const char* describe(Role);

struct Source {
    std::string file;
    std::size_t line{};
    auto operator<=>(const Source&) const = default;
};

struct Node {
    std::string path;
    Kind kind;
    Bit width = 1;
    bool opaque = false;
    bool output = false;  // A register can also be a top-level output.
    std::string model, value;
    Source site;
    std::string id() const;
};

struct Edge {
    std::string from, to; // Typed stable IDs. A terminal connects a device and a net.
    Bit srcLow = 0, dstLow = 0, width = 1;
    Role role = Role::Data;
    std::string operation;
    Source site;
    auto operator<=>(const Edge&) const = default;
};

struct GraphSpec {
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    bool incomplete = false;
};

struct Step {
    std::string from, to, operation;
    Source site;
    Role role;
    std::string fromId, toId;
    unsigned stateDepth;
};
struct Trace {
    std::string target, targetId;
    std::vector<std::string> inputs, outputs, stops, unknown, electrical;
    std::vector<Step> steps;
};

struct Selection {
    std::string id;
    Bit low, high;
};
Selection resolve(const std::string& target, const std::vector<Node>& nodes);

// Owns a canonical snapshot. Internal indices never become external identifiers.
class HardwareGraph {
public:
    explicit HardwareGraph(GraphSpec spec);
    const std::vector<Node>& nodes() const { return spec_.nodes; }
    const std::vector<Edge>& edges() const { return spec_.edges; }
    bool incomplete() const { return spec_.incomplete; }
    Selection select(const std::string& target) const;

    std::vector<Trace> trace(const std::string& target, Direction direction,
                             unsigned throughState = 0) const;

private:
    struct Arc { std::size_t edge, next; };
    struct Adjacency { std::vector<Arc> in, out; };
    GraphSpec spec_;
    std::map<std::string, std::size_t> index_;
    std::vector<Adjacency> adjacency_;
    Trace walk(std::size_t start, Bit bit, Direction direction, unsigned throughState) const;
};
} // namespace rtlq
