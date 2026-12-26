#include "analysis_detail.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace rtlq {
const Node& detail::checkRun(const HardwareGraph& graph, const std::string& source,
                             std::size_t samples, bool mixed) {
    const Node* found = nullptr;
    std::size_t unknowns = 0, dacs = 0;
    for (const auto& n : graph.nodes()) {
        if (n.kind == Kind::Device && (n.model == "V" || n.model == "I") && n.id() == source)
            found = &n;
        const bool dac = n.kind == Kind::Bridge && n.model == "dac";
        if (dac) ++dacs;
        if (dac || n.kind == Kind::Net ||
            (n.kind == Kind::Device && (n.model == "V" || n.model == "L"))) ++unknowns;
    }
    if (!found) throw TargetError("Expected an independent voltage or current source: " + source);
    if (mixed && dacs > 6) throw DcError("Transient analysis supports at most 6 DACs");
    // Bound dense elimination and graph traversal separately. A small matrix
    // can still have many parallel devices or a large digital cone.
    const double solves = double(samples) * (mixed ? (1u << dacs) : 1u);
    if (solves * unknowns * unknowns * unknowns > 2e9 ||
        solves * (graph.nodes().size() + graph.edges().size()) > 2e7)
        throw DcError("Analysis work limit exceeded. Reduce the sample count or circuit size.");
    return *found;
}

FrequencyResponse frequencyResponse(const HardwareGraph& graph, const AcSweep& sweep) {
    const auto [source, target, start, stop, count] = sweep;
    if (!std::isfinite(start) || !std::isfinite(stop) || start <= 0 || stop <= start ||
        count < 2 || count > 10001)
        throw std::invalid_argument("AC requires 0 < start < stop and 2 to 10001 points");
    const auto& input = detail::checkRun(graph, source, count, false);
    graph.select(target);
    const bool voltage = target.starts_with("net:");
    if (!voltage && !target.starts_with("dev:"))
        throw TargetError("AC target must be a net voltage or device current: " + target);
    FrequencyResponse result;
    result.sourceUnit = input.model == "V" ? "V" : "A";
    result.targetUnit = voltage ? "V" : "A";
    result.hz.reserve(count);
    result.values.reserve(count);
    const double a = std::log(start), b = std::log(stop);
    for (unsigned i = 0; i < count; ++i) {
        const double frequency = !i ? start : (i + 1 == count ? stop :
            std::exp(std::lerp(a, b, double(i) / (count - 1))));
        if (!std::isfinite(frequency) || (i && frequency <= result.hz.back()))
            throw std::invalid_argument("Frequency spacing is below numerical resolution");
        result.hz.push_back(frequency);
        try {
            const auto point = solveAc(graph, source, frequency);
            const auto response = (voltage ? point.volts : point.amps).at(target);
            const double amplitude = std::abs(response);
            if (!std::isfinite(amplitude)) throw DcError("Response magnitude overflow");
            result.values.push_back(response);
            if (amplitude > std::abs(result.values[result.peakIndex])) result.peakIndex = i;
        } catch (const DcError& e) {
            throw DcError("AC sample " + std::to_string(i) + ": " + e.what());
        }
    }
    // Interpolate in dB versus log frequency, without extrapolating outside
    // the sweep. A zero endpoint has no finite logarithm.
    const double peak = std::abs(result.values[result.peakIndex]);
    if (peak == 0) return result;
    const double half = std::log(peak) - std::numbers::ln2 / 2;
    auto edge = [&](bool lower) -> std::optional<double> {
        auto i = result.peakIndex;
        while (lower ? i > 0 : i + 1 < count) {
            const auto next = lower ? i - 1 : i + 1;
            const double mag = std::abs(result.values[next]);
            if (!mag) return {};
            const double level = std::log(mag);
            if (level <= half) {
                const double prev = std::log(std::abs(result.values[i]));
                return std::exp(std::lerp(std::log(result.hz[i]), std::log(result.hz[next]),
                                          (prev - half) / (prev - level)));
            }
            i = next;
        }
        return {};
    };
    result.lowerHz = edge(true);
    result.upperHz = edge(false);
    return result;
}
} // namespace rtlq
