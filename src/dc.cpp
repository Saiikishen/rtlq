#include "analysis_detail.hpp"
#include "rtlq/circuit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace rtlq {
namespace {
constexpr std::size_t maxUnknowns = 512;
constexpr double absoluteTolerance = 1e-12; // A in KCL, V in voltage constraints
constexpr double relativeTolerance = 1e-9;

template<class T>
using Matrix = std::vector<std::vector<T>>;

template<class T>
struct Branch {
    char model;
    double value;
    std::string p, n;
    std::size_t current{}; // MNA current variable for V, L and ideal DAC drives
    T coefficient{}; // capacitor admittance or inductor impedance
    double previous{}; // capacitor voltage or inductor current at the last accepted step
};

[[noreturn]] void singular(const std::string& id) {
    throw DcError("Singular or ill-conditioned system at " + id +
                  ". Check for floating nets and loops of ideal voltage sources or DC shorts.");
}

template<class T>
T checked(T number, const std::string& id) {
    if (!std::isfinite(std::abs(number))) throw DcError("Solver numerical overflow at " + id);
    return number;
}

double history(const std::map<std::string, double>& values, const std::string& id) {
    const auto it = values.find(id);
    if (it == values.end() || !std::isfinite(it->second))
        throw DcError("Missing or invalid transient history for " + id);
    return it->second;
}

// Solve the augmented matrix using partial pivoting. Equilibrate the rows
// and columns first, since voltage and current unknowns use different units.
template<class T>
std::vector<T> solve(Matrix<T> a, const std::vector<std::string>& ids) {
    const auto n = ids.size();
    std::vector<double> scale(n);
    std::vector<T> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        double largest = 0;
        for (std::size_t j = 0; j < n; ++j)
            largest = std::max(largest, std::abs(checked(a[i][j], ids[i])));
        if (largest == 0) singular(ids[i]);
        for (auto& v : a[i]) v = checked(v / largest, ids[i]);
        for (std::size_t j = 0; j < n; ++j)
            scale[j] = std::max(scale[j], std::abs(a[i][j]));
    }
    for (std::size_t j = 0; j < n; ++j) {
        if (scale[j] == 0) singular(ids[j]);
        for (auto& row : a) row[j] /= scale[j];
    }

    const double tolerance = 32 * std::numeric_limits<double>::epsilon() * double(n);
    for (std::size_t k = 0; k < n; ++k) {
        auto pivot = k;
        for (auto i = k + 1; i < n; ++i)
            if (std::abs(a[i][k]) > std::abs(a[pivot][k])) pivot = i;
        if (std::abs(a[pivot][k]) <= tolerance) singular(ids[k]);
        std::swap(a[k], a[pivot]);
        for (auto i = k + 1; i < n; ++i) {
            if (a[i][k] == T{}) continue;
            const T factor = a[i][k] / a[k][k];
            for (auto j = k + 1; j <= n; ++j) a[i][j] -= factor * a[k][j];
        }
    }
    for (auto i = n; i-- > 0;) {
        T b = a[i][n];
        for (auto j = i + 1; j < n; ++j) b -= a[i][j] * x[j];
        x[i] = checked(b / a[i][i], ids[i]);
    }
    for (std::size_t i = 0; i < n; ++i) x[i] = checked(x[i] / scale[i], ids[i]);
    return x;
}

// The derivative coefficient is zero at DC, j*omega in phasor analysis
// and 1/dt for backward Euler. Only the latter has nonzero history terms.
template<class T>
auto analyze(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts,
             const std::string& source, double excitation, T derivative, const DcResult* previous) {
    constexpr bool ac = std::is_same_v<T, std::complex<double>>;
    const std::string mode = ac ? "AC" : previous ? "Transient" : "DC";
    std::map<std::string, std::size_t> nets;
    std::map<std::string, Branch<T>> branches;
    std::vector<std::string> ids;
    bool reference = false;
    bool sourceFound = false;
    for (const auto& node : graph.nodes()) {
        if (node.kind != Kind::Reference && node.kind != Kind::Net &&
            node.kind != Kind::Device && node.kind != Kind::Bridge) continue;
        const auto id = node.id();
        if (node.kind == Kind::Reference) {
            if (id != "net:0") throw DcError("Invalid reference " + id);
            reference = true;
        } else if (node.kind == Kind::Net) {
            nets.emplace(id, ids.size());
            ids.push_back(id);
        } else if (node.kind == Kind::Device) {
            if (node.model.size() != 1 ||
                std::string_view("RLCVI").find(node.model.front()) == std::string_view::npos)
                throw DcError("Unsupported " + mode + " device " + id);
            double value;
            try { value = parseSpiceValue(node.value); }
            catch (const BuildError& e) { throw DcError(id + ": " + e.what()); }
            const char model = node.model.front();
            if (model == 'V' || model == 'I') {
                if (id == source) {
                    value = excitation;
                    sourceFound = true;
                } else if (ac) value = 0;
            } else if (value <= 0) throw DcError("Nonpositive passive value at " + id);
            branches.emplace(id, Branch<T>{model, value, {}, {}, ids.size()});
            if (model == 'V' || model == 'L') ids.push_back(id);
        } else if (node.kind == Kind::Bridge && node.model != "adc") {
            if (node.model != "dac") throw DcError("Unsupported " + mode + " bridge " + id);
            double value = 0;
            if (!ac) {
                const auto drive = dacVolts.find(id);
                if (drive == dacVolts.end()) throw DcError("Missing DAC drive for " + id);
                if (!std::isfinite(drive->second)) throw DcError("Non-finite DAC drive for " + id);
                value = drive->second;
            }
            branches.emplace(id, Branch<T>{'V', value, {}, "net:0", ids.size()});
            ids.push_back(id);
        }
        if (ids.size() > maxUnknowns)
            throw DcError(mode + " system exceeds " + std::to_string(maxUnknowns) + " unknowns");
    }
    if ((ac || previous || !source.empty()) && !sourceFound)
        throw DcError("Expected an independent voltage or current source: " + source);
    for (const auto& [id, volts] : dacVolts)
        if (!id.starts_with("bridge:") || !branches.contains(id))
            throw DcError("Unknown DAC drive " + id);
    if (!reference) throw DcError(mode + " analysis requires reference net:0");
    for (const auto& e : graph.edges()) {
        const bool drive = e.role == Role::Dac && e.from.starts_with("bridge:");
        if (!drive && e.role != Role::Terminal) continue;
        if (!branches.contains(e.from) || (!drive && e.operation != "p" && e.operation != "n"))
            throw DcError("Invalid " + mode + " terminal at " + e.from);
        auto& branch = branches.at(e.from);
        auto& pin = (drive || e.operation == "p") ? branch.p : branch.n;
        if (!pin.empty()) throw DcError("Duplicate " + mode + " terminal at " + e.from);
        pin = e.to;
    }

    // Ground is fixed at zero, so it has no row or column.
    const auto n = ids.size();
    nets.emplace("net:0", n);
    Matrix<T> a(n, std::vector<T>(n + 1));
    auto stamp = [&](std::size_t row, std::size_t col, T v) {
        if (row != n && col != n) a[row][col] += v;
    };
    for (auto& [id, b] : branches) {
        if (!nets.contains(b.p) || !nets.contains(b.n))
            throw DcError("Missing " + mode + " pin on " + id);
        const auto p = nets.at(b.p), q = nets.at(b.n);
        if (b.model == 'C' || b.model == 'L') {
            b.coefficient = checked(derivative * b.value, id);
            if (derivative != T{} && b.coefficient == T{})
                throw DcError("Solver numerical underflow at " + id);
            if (previous) {
                b.previous = b.model == 'L' ? history(previous->amps, id)
                    : checked(history(previous->volts, b.p) - history(previous->volts, b.n), id);
            }
        }
        if (b.model == 'V' || b.model == 'L') {
            // A voltage constraint adds a KCL branch current and one row.
            // For L the row is Vp - Vn - Z*I = -Z*Iprev.
            stamp(p, b.current, 1);
            stamp(q, b.current, -1);
            stamp(b.current, p, 1);
            stamp(b.current, q, -1);
            a[b.current][b.current] = -b.coefficient;
            a[b.current][n] = b.model == 'V' ? T(b.value) : -b.coefficient * b.previous;
        } else if (p != q) {
            // A capacitor draws Y * (Vp - Vn - Vprev).
            if (b.model != 'I') {
                const T g = b.model == 'R' ? T(checked(1 / b.value, id)) : b.coefficient;
                stamp(p, p, g);
                stamp(q, q, g);
                stamp(p, q, -g);
                stamp(q, p, -g);
            }
            const T injection = b.model == 'I' ? T(-b.value) : b.coefficient * b.previous;
            if (p != n) a[p][n] += injection;
            if (q != n) a[q][n] -= injection;
        }
    }

    auto x = solve(std::move(a), ids);
    x.push_back(0); // net:0
    std::conditional_t<ac, AcResult, DcResult> result;
    for (const auto& [id, i] : nets) result.volts.emplace(id, x[i]);
    // Recompute currents from the reported voltages. Catch ill-conditioned
    // solutions where cancellation in a resistor drop would violate KCL.
    std::vector<T> balance(n + 1);
    std::vector<double> magnitude(n + 1);
    for (const auto& [id, b] : branches) {
        const auto p = nets.at(b.p), q = nets.at(b.n);
        T amps{};
        if (b.model == 'R') amps = checked((x[p] - x[q]) / b.value, id);
        else if (b.model == 'I') amps = b.value;
        else if (b.model == 'C') amps = checked(b.coefficient * (x[p] - x[q] - b.previous), id);
        else if (b.model == 'V' || b.model == 'L') {
            amps = x[b.current];
            const T target = b.model == 'V' ? T(b.value)
                : checked(b.coefficient * (amps - b.previous), id);
            if (std::abs(checked(x[p] - x[q] - target, id)) >
                absoluteTolerance + relativeTolerance * std::abs(target))
                throw DcError(mode + " voltage constraint lost precision at " + id);
        }
        result.amps.emplace(id, amps);
        if (p == q) continue;
        balance[p] += amps;
        balance[q] -= amps;
        magnitude[p] += std::abs(amps);
        magnitude[q] += std::abs(amps);
    }
    for (const auto& [id, i] : nets)
        if (std::abs(checked(balance[i], id)) >
            absoluteTolerance + relativeTolerance * checked(magnitude[i], id))
            throw DcError(mode + " current balance lost precision at " + id);
    return result;
}
} // namespace

DcResult solveDc(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts) {
    return analyze(graph, dacVolts, {}, 0, 0.0, nullptr);
}

DcResult detail::solveDcAt(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts,
                           const std::string& source, double value) {
    return analyze(graph, dacVolts, source, value, 0.0, nullptr);
}

AcResult solveAc(const HardwareGraph& graph, const std::string& source, double frequencyHz) {
    const double omega = 2 * std::numbers::pi * frequencyHz;
    if (!(omega > 0) || !std::isfinite(omega)) throw DcError("Invalid AC frequency");
    return analyze(graph, {}, source, 1, std::complex<double>{0, omega}, nullptr);
}

DcResult solveStep(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts,
                   const DcResult& previous, double dt, const std::string& source, double value) {
    if (!(dt > 0) || !std::isfinite(dt) || !std::isfinite(1 / dt))
        throw DcError("Invalid transient time step");
    if (!std::isfinite(value)) throw DcError("Non-finite source drive for " + source);
    return analyze(graph, dacVolts, source, value, 1 / dt, &previous);
}
} // namespace rtlq
