#include "wave_command.hpp"
#include "plot.hpp"
#include "rtlq/circuit.hpp"

#include <charconv>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numbers>
#include <string_view>
#include <nlohmann/json.hpp>

namespace rtlq {
namespace {
using Json = nlohmann::json;

std::string canonical(std::string id) {
    for (char& c : id)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return id;
}

double scalar(const std::string& text) {
    try { return parseSpiceValue(text); }
    catch (const BuildError& e) { throw std::invalid_argument(e.what()); }
}

Json nullable(std::optional<double> value) {
    return value ? Json(*value) : Json(nullptr);
}

void printAc(const AcSweep& sweep, const FrequencyResponse& r, const WaveCommand& cmd) {
    const auto unit = r.targetUnit + "/" + r.sourceUnit;
    const auto peak = std::abs(r.values[r.peakIndex]);
    Json result;
    std::vector<PlotSeries> series;
    if (cmd.json) {
        result = {{"schema", waveSchema}, {"status", "ok"}, {"analysis", "ac"},
                  {"source", sweep.source}, {"target", sweep.target}, {"unit", unit},
                  {"spacing", "log"}, {"samples", Json::array()},
                  {"peak_hz", peak ? Json(r.hz[r.peakIndex]) : Json(nullptr)}, {"peak_magnitude", peak},
                  {"lower_half_power_hz", nullable(r.lowerHz)}, {"upper_half_power_hz", nullable(r.upperHz)}};
    } else if (cmd.svg) {
        series = {{sweep.target + "   Magnitude (" + unit + ")", "dB", {}},
                  {sweep.target + "   Phase", "deg", {}}};
    } else if (cmd.csv) {
        std::cout << "frequency_hz,real,imag,magnitude,db,phase_deg\n";
    } else {
        std::cout << "AC response  " << sweep.source << " -> " << sweep.target << " (" << unit << ")\n";
        if (peak) std::cout << "Sampled peak " << peak << " at " << r.hz[r.peakIndex] << " Hz\n";
        if (r.lowerHz) std::cout << "Lower half-power estimate " << *r.lowerHz << " Hz\n";
        if (r.upperHz) std::cout << "Upper half-power estimate " << *r.upperHz << " Hz\n";
        std::cout << "frequency_hz\tmagnitude\tdB\tphase_deg\n";
    }
    const double missing = std::numeric_limits<double>::quiet_NaN();
    for (std::size_t i = 0; i < r.hz.size(); ++i) {
        const auto z = r.values[i];
        const double mag = std::abs(z);
        const double db = mag ? 20 * std::log10(mag) : missing;
        const double phase = mag ? std::arg(z) * (180 / std::numbers::pi) : missing;
        if (cmd.json) {
            result["samples"].push_back({{"frequency_hz", r.hz[i]}, {"real", z.real()},
                {"imag", z.imag()}, {"magnitude", mag}, {"db", mag ? Json(db) : Json(nullptr)},
                {"phase_deg", mag ? Json(phase) : Json(nullptr)}});
        } else if (cmd.svg) {
            series[0].values.push_back(db);
            series[1].values.push_back(phase);
        } else if (cmd.csv) {
            std::cout << r.hz[i] << ',' << z.real() << ',' << z.imag() << ',' << mag << ',';
            if (mag) std::cout << db << ',' << phase;
            else std::cout << ',';
            std::cout << '\n';
        } else {
            std::cout << r.hz[i] << '\t' << mag << '\t';
            if (mag) std::cout << db << '\t' << phase;
            else std::cout << "n/a\tn/a";
            std::cout << '\n';
        }
    }
    if (cmd.svg) {
        std::vector<double> markers;
        if (r.lowerHz) markers.push_back(*r.lowerHz);
        if (r.upperHz) markers.push_back(*r.upperHz);
        std::cout << plotSvg("Frequency response", r.hz, series, true, markers);
    }
    if (cmd.json) std::cout << result.dump() << '\n';
}

void printTransient(const Transient& run, const TransientResponse& r, const WaveCommand& cmd,
                    const std::string& top) {
    if (cmd.json) {
        Json result{{"schema", waveSchema}, {"analysis", "tran"}, {"status", "ok"}, {"top", top},
            {"method", "backward_euler"}, {"source", run.source}, {"source_unit", r.sourceUnit},
            {"initial", r.initial}, {"to", run.to}, {"delay_s", run.delay}, {"width_s", nullable(run.width)},
            {"step_s", run.step}, {"time_s", r.seconds}, {"waves", Json::array()},
            {"transitions", Json::array()}};
        for (const auto& w : r.waves)
            result["waves"].push_back({{"target", w.target}, {"unit", w.unit}, {"values", w.values},
                {"final_dc", nullable(w.finalDc)}, {"settling_2pct_s", nullable(w.settling2PercentSeconds)}});
        for (const auto& t : r.transitions)
            result["transitions"].push_back({{"bridge", t.bridge}, {"signal", t.signal}, {"kind", t.kind},
                {"bit", t.bit}, {"index", t.index}, {"time_s", r.seconds[t.index]},
                {"previous_time_s", r.seconds[t.index - 1]}});
        std::cout << result.dump() << '\n';
    } else if (cmd.svg) {
        std::vector<PlotSeries> series;
        for (const auto& w : r.waves)
            series.push_back({w.target, w.unit, w.values, w.unit == "bit"});
        std::vector<double> markers;
        for (const auto& t : r.transitions) markers.push_back(r.seconds[t.index]);
        std::cout << plotSvg("Transient response", r.seconds, series, false, markers);
    } else {
        if (!cmd.csv) {
            std::cout << "Transient response  " << run.source << "  " << r.initial << " -> "
                      << run.to << ' ' << r.sourceUnit << "  (backward Euler)\n";
            for (const auto& w : r.waves)
                if (w.settling2PercentSeconds)
                    std::cout << "  " << w.target << "  2% settling estimate "
                              << *w.settling2PercentSeconds << " s after step\n";
            for (const auto& t : r.transitions)
                std::cout << "  " << r.seconds[t.index] << " s  " << t.bridge << "  "
                          << t.signal << " = " << t.bit << '\n';
        }
        const char sep = cmd.csv ? ',' : '\t';
        std::cout << "time_s";
        for (const auto& w : r.waves) std::cout << sep << w.target << '[' << w.unit << ']';
        std::cout << '\n';
        for (std::size_t i = 0; i < r.seconds.size(); ++i) {
            std::cout << r.seconds[i];
            for (const auto& w : r.waves) std::cout << sep << w.values[i];
            std::cout << '\n';
        }
    }
}
} // namespace

bool WaveCommand::consume(const std::string& flag, int& i, int argc, char** argv) {
    if (flag == "--csv" || flag == "--svg") {
        if (csv || svg || json) throw std::invalid_argument("Choose one of --json, --csv or --svg");
        csv = flag == "--csv";
        svg = flag == "--svg";
        return true;
    }
    const bool shared = flag == "--source" || flag == "--target" || flag == "--stop";
    const bool specific = ac ? (flag == "--start" || flag == "--points")
                             : (flag == "--to" || flag == "--step" || flag == "--delay" || flag == "--width");
    if (!shared && !specific) return false;
    if (++i >= argc || !*argv[i] || std::string_view(argv[i]).starts_with("--"))
        throw std::invalid_argument("Missing value for " + flag);
    if (flag == "--target") targets.push_back(canonical(argv[i]));
    else if (!options.emplace(flag, argv[i]).second) throw std::invalid_argument("Duplicate " + flag);
    return true;
}

void WaveCommand::run(const HardwareGraph& graph, const Bias& bias, const std::string& top) const {
    auto required = [&](const char* key) -> const std::string& {
        auto it = options.find(key);
        if (it == options.end()) throw std::invalid_argument(std::string("Missing ") + key);
        return it->second;
    };
    auto source = canonical(required("--source"));
    if (!source.starts_with("dev:")) source = "dev:" + source;
    const double stop = scalar(required("--stop"));
    std::cout << std::setprecision(csv ? std::numeric_limits<double>::max_digits10 : 10);
    if (ac) {
        if (targets.size() != 1) throw std::invalid_argument("AC requires exactly one --target");
        unsigned count = 101;
        if (options.contains("--points")) {
            const auto& arg = options.at("--points");
            const char* end = arg.data() + arg.size();
            auto [ptr, ec] = std::from_chars(arg.data(), end, count);
            if (ec != std::errc{} || ptr != end) throw std::invalid_argument("Expected integer --points");
        }
        AcSweep sweep{source, targets.front(), scalar(required("--start")), stop, count};
        printAc(sweep, frequencyResponse(graph, sweep), *this);
    } else {
        Transient run{source, targets, scalar(required("--to")), scalar(required("--step")), stop, 0, {}};
        if (options.contains("--delay")) run.delay = scalar(options.at("--delay"));
        if (options.contains("--width")) run.width = scalar(options.at("--width"));
        printTransient(run, transient(graph, run, bias), *this, top);
    }
}
} // namespace rtlq
