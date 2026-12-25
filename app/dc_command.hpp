#pragma once
#include "rtlq/mixed.hpp"

namespace rtlq {
inline constexpr auto dcSchema = "rtlq/phase3";
// Consume one repeated --adc, --dac or --set argument. Throw invalid_argument
// for usage errors before loading a circuit or invoking Slang.
void addBias(Bias& bias, const std::string& option, const std::string& argument);
void printDc(const OperatingPoint& point, const Bias& bias, const std::string& top, bool json);
} // namespace rtlq
