#include "plot.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace rtlq {
namespace {
constexpr double left = 130, right = 1010, row = 232, height = 160;

std::string escape(std::string_view s) {
    std::string text;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        // Preserve the micro prefix when a Windows shell transcodes stdout.
        if (s.substr(i, 2) == "µ") {
            text += "&#181;";
            ++i;
            continue;
        }
        switch (c) {
            case '&': text += "&amp;"; break;
            case '<': text += "&lt;"; break;
            case '>': text += "&gt;"; break;
            case '"': text += "&quot;"; break;
            case '\'': text += "&apos;"; break;
            default: text += static_cast<unsigned char>(c) < 32 ? ' ' : c;
        }
    }
    return text;
}

std::string number(double v) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(5) << v;
    return out.str();
}

struct Scale {
    double factor;
    std::string suffix;
};

// Scale before taking differences so opposite-sign extremes cannot overflow.
Scale scaleFor(double peak, const std::string& unit) {
    int exponent = peak == 0 ? 0 : 3 * int(std::floor(std::log10(peak) / 3));
    if (unit != "s" && unit != "V" && unit != "A" && !unit.empty() && std::abs(exponent) <= 12)
        exponent = 0;
    exponent = std::clamp(exponent, -321, 306);
    constexpr const char* prefixes[]{"f", "p", "n", "µ", "m", "", "k", "M", "G", "T"};
    std::string prefix = exponent >= -15 && exponent <= 12
        ? prefixes[exponent / 3 + 5] : "e" + std::to_string(exponent) + " ";
    return {std::pow(10., exponent), prefix + unit};
}

// About five major ticks, at exact multiples of a readable increment.
template<class Emit>
void ticks(double low, double high, Emit emit) {
    const double raw = (high - low) / 5;
    const double base = std::pow(10., std::floor(std::log10(raw)));
    double step = 10 * base;
    for (double size : {1., 2., 2.5, 5.}) {
        if (size * base >= raw) { step = size * base; break; }
    }
    const double first = std::ceil(low / step - 1e-10);
    for (int i = 0; i < 8; ++i) {
        double value = (first + i) * step;
        if (value > high + step * 1e-10) break;
        emit(value == 0 ? 0 : value);
    }
}

// log1p retains precision for narrow sweeps, while the difference of logs
// avoids overflowing a ratio spanning hundreds of orders of magnitude.
double decades(double start, double value) {
    if (value - start < start)
        return std::log1p((value - start) / start) / std::log(10.);
    return std::log10(value) - std::log10(start);
}

struct Tick {
    double pixel;
    std::string label;
};
} // namespace

std::string plotSvg(const std::string& title, const std::vector<double>& x,
                    const std::vector<PlotSeries>& series, bool logFrequency,
                    const std::vector<double>& markers) {
    if (x.empty() || series.empty()) throw std::invalid_argument("Empty plot");
    for (std::size_t i = 0; i < x.size(); ++i)
        if (!std::isfinite(x[i]) || x[i] < 0 || (logFrequency && !x[i]) || (i && x[i] <= x[i - 1]))
            throw std::invalid_argument("Expected increasing times or positive frequencies");

    const double start = x.front(), end = x.back();
    const auto time = scaleFor(end, "s");
    const double span = logFrequency ? decades(start, end) : (end - start) / time.factor;
    auto horizontal = [&](double value) {
        if (start == end) return (left + right) / 2;
        const double distance = logFrequency ? decades(start, value) : (value - start) / time.factor;
        return left + (right - left) * (distance / span);
    };
    std::vector<Tick> grid;
    if (logFrequency) {
        auto mark = [&](double hz) {
            const auto scale = scaleFor(hz, "");
            grid.push_back({horizontal(hz), number(hz / scale.factor) + scale.suffix});
        };
        mark(start);
        // Prefer decade ticks on wide sweeps, always retaining both endpoints.
        if (span > 1.25) {
            const int stride = int(std::ceil(span / 8));
            for (int d = int(std::ceil(std::log10(start))); d < std::log10(end); d += stride) {
                const double hz = std::pow(10., d);
                if (hz <= start || hz >= end) continue;
                const double px = horizontal(hz);
                if (px - grid.back().pixel >= 100 && right - px >= 100) mark(hz);
            }
        } else if (span > 0) {
            for (int i = 1; i < 5; ++i) {
                const double hz = start * std::pow(10., span * i / 5);
                if (hz > start && hz < end && horizontal(hz) - grid.back().pixel >= 100 &&
                    right - horizontal(hz) >= 100) mark(hz);
            }
        }
        if (end > start) mark(end);
    } else if (span == 0) {
        grid.push_back({horizontal(start), number(start / time.factor)});
    } else {
        ticks(start / time.factor, end / time.factor, [&](double t) {
            const double ratio = (t - start / time.factor) / span;
            grid.push_back({left + (right - left) * ratio, number(t)});
        });
    }

    std::ostringstream svg;
    svg.imbue(std::locale::classic());
    const int firstPanel = markers.empty() ? 110 : 147;
    const int bottom = firstPanel + int(series.size() - 1) * int(row) + int(height);
    svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1080\" height=\"" << bottom + 88
        << "\" viewBox=\"0 0 1080 " << bottom + 88 << "\" role=\"img\""
           " font-family=\"Segoe UI,DejaVu Sans,sans-serif\" font-size=\"15\" fill=\"#354961\">\n"
        << "<title>" << escape(title) << "</title>\n"
        << "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>\n";
    auto text = [&](double px, double py, const std::string& label, const char* anchor = "start",
                    int size = 15, int weight = 400) {
        svg << "<text x=\"" << px << "\" y=\"" << py << "\" text-anchor=\"" << anchor
            << "\" font-size=\"" << size << "\" font-weight=\"" << weight << "\">"
            << escape(label) << "</text>\n";
    };
    text(36, 43, title, "start", 26, 650);
    text(right, 42, "RTLQ  /  " + std::to_string(x.size()) + (x.size() == 1 ? " sample" : " samples"), "end");
    svg << std::fixed << std::setprecision(3);
    for (const auto& t : grid) text(t.pixel, bottom + 31, t.label, "middle");
    text((left + right) / 2, bottom + 64, logFrequency ? "Frequency (Hz, log scale)"
         : "Time (" + time.suffix + ")", "middle", 17, 600);

    std::vector<double> guides;
    if (!markers.empty()) {
        text(36, 81, logFrequency ? "Half power" : "Transitions", "start", 14, 600);
        for (double xValue : markers) {
            const auto px = horizontal(xValue);
            if (px < left || px > right || (!guides.empty() && px - guides.back() < 118)) continue;
            const auto unit = logFrequency ? scaleFor(xValue, "") : time;
            const auto label = number(xValue / unit.factor) + " " + unit.suffix + (logFrequency ? "Hz" : "");
            text(px, 81, label, px < left + 45 ? "start" : "middle", 14, 600);
            guides.push_back(px);
        }
    }
    double top = firstPanel;
    constexpr const char* colors[]{"#00796f", "#3b57b4", "#a44817", "#8140a2", "#2070a3", "#a62d5d"};
    std::size_t index = 0;
    for (const auto& s : series) {
        if (s.values.size() != x.size()) throw std::invalid_argument("Plot sample count mismatch");
        const char* color = colors[index++ % 6];
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (double v : s.values) {
            if (!std::isfinite(v)) continue;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        const bool defined = lo <= hi;
        const auto scale = scaleFor(defined ? std::max(std::abs(lo), std::abs(hi)) : 0, s.unit);
        svg << "<g><title>" << escape(s.label) << "</title>\n"
            << "<rect x=\"" << left << "\" y=\"" << top - 25 << "\" width=\"22\" height=\"4\" fill=\""
            << color << "\"/>\n";
        std::string label = s.label;
        if (label.size() > 54) {
            std::size_t cut = 51;
            while (cut && (label[cut] & 0xc0) == 0x80) --cut;
            label = label.substr(0, cut) + "...";
        }
        text(left + 32, top - 17, label, "start", 17, 600);
        text(right, top - 17, scale.suffix, "end", 16, 600);
        svg << "<rect x=\"" << left << "\" y=\"" << top << "\" width=\"" << right - left
            << "\" height=\"" << height << "\" fill=\"#f8fafc\" stroke=\"#d9e2ea\"/>\n";
        for (const auto& t : grid)
            svg << "<path d=\"M" << t.pixel << ' ' << top << 'v' << height << "\" stroke=\"#dae3eb\"/>\n";

        if (!defined) {
            text((left + right) / 2, top + height / 2 + 5, "No finite samples", "middle");
        } else {
            lo /= scale.factor;
            hi /= scale.factor;
            const bool logic = s.stepped && s.unit != "V" && s.unit != "A" && lo >= 0 && hi <= 1;
            if (logic) { lo = 0; hi = 1; }
            if (lo > 0 && lo < (hi - lo) * 0.1) lo = 0;
            if (hi < 0 && -hi < (hi - lo) * 0.1) hi = 0;
            // A flat trace belongs in the center, without magnifying roundoff.
            if (hi - lo <= 1e-4 * std::max(std::abs(hi), std::abs(lo))) {
                const double pad = hi == 0 ? 1 : std::abs(hi) * 0.05;
                lo -= pad;
                hi += pad;
            }
            auto vertical = [&](double v) {
                return top + 8 + (height - 16) * (1 - (v - lo) / (hi - lo));
            };
            auto mark = [&](double v) {
                const auto py = vertical(v);
                text(left - 14, py + 5, number(v), "end");
                svg << "<path d=\"M" << left << ' ' << py << 'h' << right - left
                    << "\" stroke=\"" << (v == 0 ? "#b1bfce" : "#dae3eb") << "\"/>\n";
            };
            if (logic) { mark(0); mark(1); }
            else ticks(lo, hi, mark);

            for (double px : guides)
                svg << "<path d=\"M" << px << ' ' << top << 'v' << height
                    << "\" stroke=\"#677d97\" stroke-dasharray=\"5 4\"/>\n";
            svg << "<path fill=\"none\" stroke=\"" << color
                << "\" stroke-width=\"2.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" d=\"";
            bool open = false;
            for (std::size_t i = 0; i < x.size(); ++i) {
                if (!std::isfinite(s.values[i])) { open = false; continue; }
                const auto px = horizontal(x[i]), py = vertical(s.values[i] / scale.factor);
                if (!open) svg << 'M' << px << ' ' << py << "h0";
                else if (s.stepped) svg << 'H' << px << 'V' << py;
                else svg << 'L' << px << ' ' << py;
                open = true;
            }
            svg << "\"/>\n";
        }
        svg << "</g>\n";
        top += row;
    }
    svg << "</svg>\n";
    return svg.str();
}
} // namespace rtlq
