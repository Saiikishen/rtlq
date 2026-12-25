#pragma once
#include "rtlq/graph.hpp"

namespace rtlq {
// Parse a finite SPICE literal in base units. M means milli, MEG means mega.
// Invalid or out-of-range literals throw BuildError.
double parseSpiceValue(const std::string& literal);

// Flatten a SPICE deck, qualifying instance-local names as x1/x2/name.
// Top-level bridge annotations bind electrical nets to existing RTL ports.
// Parsing and validation finish before the caller's graph is modified.
void addCircuit(GraphSpec& spec, const std::string& file);
} // namespace rtlq
