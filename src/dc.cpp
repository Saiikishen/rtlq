#include "rtlq/dc.hpp"
#include "rtlq/circuit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace rtlq {
namespace {
constexpr std::size_t maxUnknowns = 512;
constexpr double absoluteTolerance = 1e-12; // A in KCL, V in voltage constraints
constexpr double relativeTolerance = 1e-9;
using Matrix = std::vector<std::vector<double>>;

struct Branch {
    char model;
    double value;
    std::string p, n;
    std::size_t current{}; // MNA current variable for V, L and ideal DAC drives
};

[[noreturn]] void singular(const std::string& id) {
    throw DcError("Singular or ill-conditioned DC system at " + id +
                  ". Check for floating nets and loops of ideal voltage sources or inductors.");
}

double checked(double number, const std::string& id) {
    if (!std::isfinite(number)) throw DcError("DC numerical overflow at " + id);
    return number;
}

// Solve the augmented matrix using partial pivoting. Equilibrate the rows
// and columns first, since voltage and current unknowns use different units.
std::vector<double> solve(Matrix a, const std::vector<std::string>& ids) {
    const auto n = ids.size();
    std::vector<double> scale(n), x(n);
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
            if (a[i][k] == 0) continue;
            const double factor = a[i][k] / a[k][k];
            for (auto j = k + 1; j <= n; ++j) a[i][j] -= factor * a[k][j];
        }
    }
    for (auto i = n; i-- > 0;) {
        double b = a[i][n];
        for (auto j = i + 1; j < n; ++j) b -= a[i][j] * x[j];
        x[i] = checked(b / a[i][i], ids[i]);
    }
    for (std::size_t i = 0; i < n; ++i) x[i] = checked(x[i] / scale[i], ids[i]);
    return x;
}
} // namespace

DcResult solveDc(const HardwareGraph& graph, const std::map<std::string, double>& dacVolts) {
    std::map<std::string, std::size_t> nets;
    std::map<std::string, Branch> branches;
    std::vector<std::string> ids;
    bool reference = false;
    for (const auto& node : graph.nodes()) {
        if (node.kind != Kind::Reference && node.kind != Kind::Net &&
            node.kind != Kind::Device && node.kind != Kind::Bridge) continue;
        const auto id = node.id();
        if (node.kind == Kind::Reference) {
            if (id != "net:0") throw DcError("Invalid DC reference " + id);
            reference = true;
        } else if (node.kind == Kind::Net) {
            nets.emplace(id, ids.size());
            ids.push_back(id);
        } else if (node.kind == Kind::Device) {
            if (node.model.size() != 1 ||
                std::string_view("RLCVI").find(node.model.front()) == std::string_view::npos)
                throw DcError("Unsupported DC device " + id);
            double value;
            try { value = parseSpiceValue(node.value); }
            catch (const BuildError& e) { throw DcError(id + ": " + e.what()); }
            const char model = node.model.front();
            if (model != 'V' && model != 'I' && value <= 0)
                throw DcError("Nonpositive passive value at " + id);
            branches.emplace(id, Branch{model, value, {}, {}, ids.size()});
            if (model == 'V' || model == 'L') ids.push_back(id);
        } else if (node.kind == Kind::Bridge && node.model != "adc") {
            if (node.model != "dac") throw DcError("Unsupported DC bridge " + id);
            const auto drive = dacVolts.find(id);
            if (drive == dacVolts.end()) throw DcError("Missing DAC drive for " + id);
            if (!std::isfinite(drive->second)) throw DcError("Non-finite DAC drive for " + id);
            branches.emplace(id, Branch{'V', drive->second, {}, "net:0", ids.size()});
            ids.push_back(id);
        }
        if (ids.size() > maxUnknowns)
            throw DcError("DC system exceeds " + std::to_string(maxUnknowns) + " unknowns");
    }
    for (const auto& [id, volts] : dacVolts)
        if (!id.starts_with("bridge:") || !branches.contains(id))
            throw DcError("Unknown DAC drive " + id);
    if (!reference) throw DcError("DC analysis requires reference net:0");
    for (const auto& e : graph.edges()) {
        const bool drive = e.role == Role::Dac && e.from.starts_with("bridge:");
        if (!drive && e.role != Role::Terminal) continue;
        if (!branches.contains(e.from) || (!drive && e.operation != "p" && e.operation != "n"))
            throw DcError("Invalid DC terminal at " + e.from);
        auto& branch = branches.at(e.from);
        auto& pin = (drive || e.operation == "p") ? branch.p : branch.n;
        if (!pin.empty()) throw DcError("Duplicate DC terminal at " + e.from);
        pin = e.to;
    }

    // Ground is fixed at zero, so it has no row or column. Each voltage
    // constraint adds a branch current to KCL and an equation Vp - Vn = E.
    const auto n = ids.size();
    nets.emplace("net:0", n);
    Matrix a(n, std::vector<double>(n + 1));
    auto stamp = [&](std::size_t row, std::size_t col, double v) {
        if (row != n && col != n) a[row][col] += v;
    };
    for (const auto& [id, b] : branches) {
        if (!nets.contains(b.p) || !nets.contains(b.n)) throw DcError("Missing DC pin on " + id);
        const auto p = nets.at(b.p), q = nets.at(b.n);
        if (b.model == 'V' || b.model == 'L') {
            stamp(p, b.current, 1);
            stamp(q, b.current, -1);
            stamp(b.current, p, 1);
            stamp(b.current, q, -1);
            a[b.current][n] = b.model == 'V' ? b.value : 0;
        } else if (p != q && b.model == 'R') {
            const double g = checked(1 / b.value, id);
            stamp(p, p, g);
            stamp(q, q, g);
            stamp(p, q, -g);
            stamp(q, p, -g);
        } else if (p != q && b.model == 'I') {
            if (p != n) a[p][n] -= b.value;
            if (q != n) a[q][n] += b.value;
        } // A capacitor is an open circuit at DC.
    }

    auto x = solve(std::move(a), ids);
    x.push_back(0); // net:0
    DcResult result;
    for (const auto& [id, i] : nets) result.volts.emplace(id, x[i]);
    // Recompute currents from the reported voltages. Catch ill-conditioned
    // solutions where cancellation in a resistor drop would violate KCL.
    std::vector<double> balance(n + 1), magnitude(n + 1);
    for (const auto& [id, b] : branches) {
        const auto p = nets.at(b.p), q = nets.at(b.n);
        double amps = 0;
        if (b.model == 'R') amps = checked((x[p] - x[q]) / b.value, id);
        else if (b.model == 'I') amps = b.value;
        else if (b.model == 'V' || b.model == 'L') {
            amps = x[b.current];
            const double target = b.model == 'V' ? b.value : 0;
            if (std::abs(x[p] - x[q] - target) > absoluteTolerance + relativeTolerance * std::abs(target))
                throw DcError("DC voltage constraint lost precision at " + id);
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
            throw DcError("DC current balance lost precision at " + id);
    return result;
}
} // namespace rtlq
