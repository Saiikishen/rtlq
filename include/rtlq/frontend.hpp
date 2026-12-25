#pragma once
#include <cstdint>
#include <cstddef>
#include "rtlq/graph.hpp"
#include <string>
#include <vector>

namespace rtlq {
struct Port {
    std::string name, direction;
    std::uint64_t width{};
};
struct Instance {
    std::string path, definition;
    std::vector<Port> ports;
};
struct State {
    std::string path;
    Source site;
    std::vector<std::string> events;
};
struct Driver {
    std::string kind, path;
    std::int64_t low, high;
    Source site;
};
struct Report {
    std::string top;
    std::size_t nodes{}, edges{};
    std::vector<Instance> instances;
    std::vector<State> states;
    std::vector<Driver> drivers;
    std::vector<Trace> traces;
};
// All data is owned. No compiler objects or string views escape the session.
GraphSpec elaborate(const std::string& top, const std::vector<std::string>& files);
Report inspect(const std::string& top, const std::vector<std::string>& files,
               const std::string& target);
} // namespace rtlq
