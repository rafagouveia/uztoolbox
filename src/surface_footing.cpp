#include "uzasset/surface_footing.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace uzasset {
namespace {

using D3 = fbx::Double3;

D3 add(const D3& a, const D3& b, double s = 1) { return {a[0] + b[0] * s, a[1] + b[1] * s, a[2] + b[2] * s}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
D3 unit(const D3& a, const char* what) {
    const double n = std::sqrt(dot(a, a));
    if (n < 1e-12) throw std::invalid_argument(std::string(what) + " has no length");
    return {a[0] / n, a[1] / n, a[2] / n};
}

struct Turn {
    D3 side, back, up;  // where the figure's x, y and z go
    D3 of(const D3& p) const { return add(add(add({}, side, p[0]), back, p[1]), up, p[2]); }
};
// Upright on `n`, the head as near to `head` as that allows.
std::optional<Turn> upright(const D3& head, const D3& n) {
    const D3 flat = add(head, n, -dot(head, n));
    if (dot(flat, flat) < 1e-18) return {};
    const D3 forward = unit(flat, "facing"), back = add({}, forward, -1);
    return Turn{cross(back, n), back, n};
}

D3 middle_of(const std::vector<D3>& points) {
    D3 sum{};
    for (const D3& p : points) sum = add(sum, p);
    return add({}, sum, 1. / static_cast<double>(points.size()));
}

// The direction in which the points spread least, by turning their table of spread until only its diagonal is left (Jacobi).
D3 thinnest(const std::vector<D3>& points, const D3& middle) {
    double a[3][3]{}, v[3][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (const D3& p : points) {
        const D3 d = add(p, middle, -1);
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) a[i][j] += d[i] * d[j];
    }
    for (int round = 0; round < 32; ++round)
        for (const auto [i, j] : {std::pair{0, 1}, std::pair{0, 2}, std::pair{1, 2}}) {
            if (a[i][j] == 0) continue;
            const double w = (a[j][j] - a[i][i]) / (2 * a[i][j]), t = (w < 0 ? -1 : 1) / (std::abs(w) + std::sqrt(w * w + 1)), c = 1 / std::sqrt(t * t + 1), s = t * c;
            for (auto& row : a) { const double x = row[i], y = row[j]; row[i] = c * x - s * y, row[j] = s * x + c * y; }
            for (int k = 0; k < 3; ++k) { const double x = a[i][k], y = a[j][k]; a[i][k] = c * x - s * y, a[j][k] = s * x + c * y; }
            for (auto& row : v) { const double x = row[i], y = row[j]; row[i] = c * x - s * y, row[j] = s * x + c * y; }
        }
    const int least = a[0][0] <= a[1][1] ? (a[0][0] <= a[2][2] ? 0 : 2) : (a[1][1] <= a[2][2] ? 1 : 2);
    return {v[0][least], v[1][least], v[2][least]};
}

} // namespace

std::optional<Footing> footing(const TriangleTree& ground, const std::vector<D3>& feet, const std::vector<D3>& body, const FootingOptions& o) {
    if (feet.size() < 3) throw std::invalid_argument("a footing needs at least three feet");
    if (o.chance.size() < 4) throw std::invalid_argument("a footing needs four numbers of chance for every try");
    const D3 level = unit(o.up, "up"), facing = unit(o.facing, "facing"), centre = middle_of(feet);
    // The ground under p against n, from `far` / 2 before it to as much behind it.
    const auto down = [&](const D3& p, const D3& n, double far) -> std::optional<D3> {
        const D3 from = add(p, n, far / 2);
        const auto hit = ground.first({from[0], from[1], from[2]}, {-n[0], -n[1], -n[2]}, far);
        if (hit.triangle == SIZE_MAX) return {};
        return add(from, n, -hit.t);
    };
    std::optional<Footing> best;
    double least = 9;
    std::size_t next = 0, stood = 0;
    const auto between = [&](double most) { return most * (2 * o.chance[next++] - 1); };
    for (std::size_t round = 0, tries = o.chance.size() / 4; round < tries; ++round) {
        D3 n = level, start = o.near;
        for (double& x : start) x += between(o.reach);
        const auto under = down(start, n, 2.4);
        if (!under) continue;
        D3 at = *under;
        const double angle = between(o.swing), c = std::cos(angle), s = std::sin(angle);
        const D3 head = add(add(add({}, facing, c), cross(n, facing), s), n, dot(n, facing) * (1 - c));
        auto turn = upright(head, n);
        std::vector<D3> hits(feet.size());
        D3 middle{};
        for (std::uint32_t step = 0; turn && step < o.steps; ++step) {
            for (std::size_t f = 0; turn && f < feet.size(); ++f) {
                const auto hit = down(add(at, turn->of(feet[f])), n, .8);
                if (hit) hits[f] = *hit;
                else turn.reset();
            }
            if (!turn) break;
            middle = middle_of(hits);
            const D3 found = thinnest(hits, middle);
            n = dot(found, n) > 0 ? found : add({}, found, -1);
            turn = upright(head, n);
            if (turn) at = add(middle, turn->of(centre), -1);
        }
        const double lean = std::acos(std::clamp(dot(n, level), -1., 1.)) * 180 / std::numbers::pi;
        if (!turn || lean > o.steepest) continue;
        ++stood;
        double off = 0;
        for (const D3& p : hits) off = std::max(off, std::abs(dot(add(p, middle, -1), n)));
        std::size_t inside = 0;
        for (const D3& b : body) {
            const D3 q = add(at, turn->of(b));
            if (const auto h = down(q, n, 1); h && dot(add(*h, q, -1), n) > .015) ++inside;
        }
        const double worst = off + .002 * static_cast<double>(inside);
        if (worst >= least) continue;
        least = worst;
        Footing f;
        at = add(at, n, -o.sink);
        for (int k = 0; k < 3; ++k) f.place[k] = {turn->side[k], turn->back[k], turn->up[k], at[k]};
        for (const D3& foot : feet) {
            const D3 q = add(at, turn->of(foot));
            const auto h = down(q, n, .8);
            f.feet.push_back(h ? dot(add(q, *h, -1), n) : .4);
        }
        f.chosen = round, f.plane_off = off, f.lean = lean, f.inside = inside;
        best = std::move(f);
    }
    if (best) best->stood = stood;
    return best;
}

} // namespace uzasset
