#pragma once
#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace rtlq {
struct Source {
    std::string file;
    std::size_t line{};
};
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
struct Step {
    std::string from, to, operation;
    Source site;
};
struct Trace {
    std::string target;
    std::vector<std::string> inputs, stops, unknown;
    std::vector<Step> steps;
};
struct Report {
    std::string top;
    std::size_t nodes{}, edges{};
    std::vector<Instance> instances;
    std::vector<State> states;
    std::vector<Driver> drivers;
    std::vector<Trace> traces;
};
struct BuildError : std::runtime_error { using std::runtime_error::runtime_error; };
struct TargetError : std::runtime_error { using std::runtime_error::runtime_error; };

// All data is owned. No compiler objects or string views escape the session.
Report inspect(const std::string& top, const std::vector<std::string>& files,
               const std::string& target);
} // namespace rtlq
