#pragma once
#include "rtlq/graph.hpp"

namespace rtlq {
// Append a flat SPICE topology. Bridge annotations bind to existing RTL ports.
// Parsing and validation finish before the caller's graph is modified.
void addCircuit(GraphSpec& spec, const std::string& file);
} // namespace rtlq
