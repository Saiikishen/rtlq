#pragma once
#include <string>
#include <vector>

namespace rtlq {
struct PlotSeries {
    std::string label, unit;
    std::vector<double> values;
    bool stepped = false;
};

// Non-finite samples break the trace. The shared x axis is in seconds or Hz.
std::string plotSvg(const std::string& title, const std::vector<double>& x,
                    const std::vector<PlotSeries>& series, bool logFrequency,
                    const std::vector<double>& markers = {});
} // namespace rtlq
