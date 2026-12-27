#include "uzasset/triangle_tree.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace uzasset {
namespace {

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 along(const Vec3& a, const Vec3& d, double t) { return {a.x + d.x * t, a.y + d.y * t, a.z + d.z * t}; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

using Three = std::array<Vec3, 3>;

// How far along `d` from `a` the triangle is met (Moeller and Trumbore 1997); below 0 for never.
double meets(const Vec3& a, const Vec3& d, const Three& t) {
    const Vec3 e1 = sub(t[1], t[0]), e2 = sub(t[2], t[0]), h = cross(d, e2);
    const double det = dot(e1, h);
    if (det == 0.0) return -1.0;
    const double inv = 1.0 / det;
    const Vec3 s = sub(a, t[0]);
    const double u = dot(s, h) * inv;
    if (!(u >= 0.0 && u <= 1.0)) return -1.0;
    const Vec3 q = cross(s, e1);
    const double v = dot(d, q) * inv;
    if (!(v >= 0.0 && u + v <= 1.0)) return -1.0;
    return dot(e2, q) * inv;
}

// All corners of one triangle on one side of the plane of the other: the cheap answer for most pairs.
bool apart(const Three& a, const Three& b) {
    const Vec3 n = cross(sub(b[1], b[0]), sub(b[2], b[0]));
    double s[3];
    for (int k = 0; k < 3; ++k) s[k] = dot(n, sub(a[k], b[0]));
    return (s[0] > 0 && s[1] > 0 && s[2] > 0) || (s[0] < 0 && s[1] < 0 && s[2] < 0);
}

bool cut(const Three& a, const Three& b) {
    if (apart(a, b) || apart(b, a)) return false;
    for (int k = 0; k < 3; ++k) {
        const double t = meets(a[k], sub(a[(k + 1) % 3], a[k]), b), s = meets(b[k], sub(b[(k + 1) % 3], b[k]), a);
        if ((t >= 0.0 && t <= 1.0) || (s >= 0.0 && s <= 1.0)) return true;
    }
    return false;
}

// Ericson, Real-Time Collision Detection, 5.1.5, with the corners that carry the point.
Vec3 closest(const Vec3& p, const Three& t, unsigned& on) {
    const Vec3 ab = sub(t[1], t[0]), ac = sub(t[2], t[0]), ap = sub(p, t[0]);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return on = 1, t[0];
    const Vec3 bp = sub(p, t[1]);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return on = 2, t[1];
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return on = 3, along(t[0], ab, d1 / (d1 - d3));
    const Vec3 cp = sub(p, t[2]);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return on = 4, t[2];
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return on = 5, along(t[0], ac, d2 / (d2 - d6));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) return on = 6, along(t[1], sub(t[2], t[1]), (d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const double sum = 1.0 / (va + vb + vc);
    on = 7;
    return along(along(t[0], ab, vb * sum), ac, vc * sum);
}

bool share(const TriangleTree::Triangle& a, const TriangleTree::Triangle& b) {
    for (const auto i : a)
        if (i == b[0] || i == b[1] || i == b[2]) return true;
    return false;
}

} // namespace

TriangleTree::TriangleTree(std::vector<Triangle> triangles, const float* points) : triangles_(std::move(triangles)), order_(triangles_.size()), points_(points) {
    if (triangles_.empty()) throw std::invalid_argument("A tree needs a triangle");
    std::iota(order_.begin(), order_.end(), 0u);
    std::vector<std::array<float, 3>> centres(triangles_.size());
    for (std::size_t i = 0; i < triangles_.size(); ++i)
        for (int k = 0; k < 3; ++k) centres[i][static_cast<std::size_t>(k)] = (points[triangles_[i][0] * 3 + k] + points[triangles_[i][1] * 3 + k] + points[triangles_[i][2] * 3 + k]) / 3.0f;
    nodes_.reserve(triangles_.size());
    build(0, static_cast<std::uint32_t>(triangles_.size()), centres);
    fit(points);
}

std::uint32_t TriangleTree::build(std::uint32_t first, std::uint32_t count, std::vector<std::array<float, 3>>& centres) {
    const auto at = static_cast<std::uint32_t>(nodes_.size());
    nodes_.push_back({{}, {}, first, count});
    if (count <= 4) return at;
    std::array<float, 3> low = centres[order_[first]], high = low;
    for (std::uint32_t i = first; i < first + count; ++i)
        for (std::size_t k = 0; k < 3; ++k) low[k] = std::min(low[k], centres[order_[i]][k]), high[k] = std::max(high[k], centres[order_[i]][k]);
    std::size_t axis = 0;
    for (std::size_t k = 1; k < 3; ++k)
        if (high[k] - low[k] > high[axis] - low[axis]) axis = k;
    const std::uint32_t half = count / 2;
    const auto begin = order_.begin() + first;
    std::nth_element(begin, begin + half, begin + count, [&](std::uint32_t a, std::uint32_t b) { return centres[a][axis] != centres[b][axis] ? centres[a][axis] < centres[b][axis] : a < b; });
    build(first, half, centres);
    const std::uint32_t right = build(first + half, count - half, centres);
    nodes_[at].first = right;
    nodes_[at].count = 0;
    return at;
}

void TriangleTree::fit(const float* points) {
    points_ = points;
    for (std::size_t i = nodes_.size(); i-- > 0;) {  // children come after their parent
        Node& n = nodes_[i];
        if (n.count == 0) {
            const Node &a = nodes_[i + 1], &b = nodes_[n.first];
            for (std::size_t k = 0; k < 3; ++k) n.low[k] = std::min(a.low[k], b.low[k]), n.high[k] = std::max(a.high[k], b.high[k]);
            continue;
        }
        n.low.fill(HUGE_VALF);
        n.high.fill(-HUGE_VALF);
        for (std::uint32_t j = n.first; j < n.first + n.count; ++j)
            for (const std::uint32_t c : triangles_[order_[j]])
                for (std::size_t k = 0; k < 3; ++k) n.low[k] = std::min(n.low[k], points[std::size_t{c} * 3 + k]), n.high[k] = std::max(n.high[k], points[std::size_t{c} * 3 + k]);
    }
}

Vec3 TriangleTree::corner(std::size_t triangle, int k) const {
    const float* p = points_ + std::size_t{triangles_[triangle][static_cast<std::size_t>(k)]} * 3;
    return {p[0], p[1], p[2]};
}

Vec3 TriangleTree::low() const { return {nodes_[0].low[0], nodes_[0].low[1], nodes_[0].low[2]}; }
Vec3 TriangleTree::high() const { return {nodes_[0].high[0], nodes_[0].high[1], nodes_[0].high[2]}; }

template <class Test> void TriangleTree::descend(const TriangleTree& other, std::vector<std::pair<std::uint32_t, std::uint32_t>>& out, const Test& skip) const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> open{{0u, 0u}};
    while (!open.empty()) {
        const auto [i, j] = open.back();
        open.pop_back();
        const Node &a = nodes_[i], &b = other.nodes_[j];
        if (a.low[0] > b.high[0] || b.low[0] > a.high[0] || a.low[1] > b.high[1] || b.low[1] > a.high[1] || a.low[2] > b.high[2] || b.low[2] > a.high[2]) continue;
        if (a.count && b.count) {
            for (std::uint32_t p = a.first; p < a.first + a.count; ++p) {
                const std::uint32_t x = order_[p];
                const Three ta{corner(x, 0), corner(x, 1), corner(x, 2)};
                for (std::uint32_t q = b.first; q < b.first + b.count; ++q) {
                    const std::uint32_t y = other.order_[q];
                    if (skip(x, y) || share(triangles_[x], other.triangles_[y])) continue;
                    if (cut(ta, {other.corner(y, 0), other.corner(y, 1), other.corner(y, 2)})) out.emplace_back(x, y);
                }
            }
        } else if (b.count || (!a.count && a.high[0] - a.low[0] + a.high[1] - a.low[1] + a.high[2] - a.low[2] > b.high[0] - b.low[0] + b.high[1] - b.low[1] + b.high[2] - b.low[2])) {
            open.emplace_back(i + 1, j);
            open.emplace_back(a.first, j);
        } else {
            open.emplace_back(i, j + 1);
            open.emplace_back(i, b.first);
        }
    }
    std::sort(out.begin(), out.end());
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> TriangleTree::crossings(const TriangleTree& other) const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    descend(other, out, [](std::uint32_t, std::uint32_t) { return false; });
    return out;
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> TriangleTree::crossings() const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    descend(*this, out, [](std::uint32_t x, std::uint32_t y) { return x >= y; });
    return out;
}

TriangleTree::Nearest TriangleTree::nearest(const Vec3& p, double reach) const {
    Nearest best;
    double limit = reach * reach;
    const double q[3] = {p.x, p.y, p.z};
    const auto away = [&](const Node& n) {
        double d = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            const double e = std::max({n.low[k] - q[k], q[k] - n.high[k], 0.0});
            d += e * e;
        }
        return d;
    };
    struct Open { std::uint32_t node; double d; };
    Open open[64];
    int depth = 0;
    open[depth++] = {0, away(nodes_[0])};
    while (depth) {
        const Open o = open[--depth];
        if (o.d > limit) continue;
        const Node& n = nodes_[o.node];
        if (n.count) {
            for (std::uint32_t j = n.first; j < n.first + n.count; ++j) {
                const std::uint32_t t = order_[j];
                unsigned on = 0;
                const Vec3 c = closest(p, {corner(t, 0), corner(t, 1), corner(t, 2)}, on), e = sub(p, c);
                const double d = dot(e, e);
                if (d < limit || (d == limit && (best.triangle == SIZE_MAX || t < best.triangle))) limit = d, best = {t, 0.0, c, on};
            }
            continue;
        }
        const Open a{o.node + 1, away(nodes_[o.node + 1])}, b{n.first, away(nodes_[n.first])};
        open[depth++] = a.d < b.d ? b : a;
        open[depth++] = a.d < b.d ? a : b;
    }
    best.distance = best.triangle == SIZE_MAX ? 0.0 : std::sqrt(limit);
    return best;
}

TriangleTree::Hit TriangleTree::first(const Vec3& origin, const Vec3& direction, double reach) const {
    Hit best{SIZE_MAX, reach};
    const double o[3] = {origin.x, origin.y, origin.z}, inv[3] = {1.0 / direction.x, 1.0 / direction.y, 1.0 / direction.z};
    const auto enters = [&](const Node& n) {
        double from = 0.0, to = best.t;
        for (std::size_t k = 0; k < 3; ++k) {
            if (std::isinf(inv[k])) {  // along the box: in it or never
                if (o[k] < n.low[k] || o[k] > n.high[k]) return HUGE_VAL;
                continue;
            }
            const double a = (n.low[k] - o[k]) * inv[k], b = (n.high[k] - o[k]) * inv[k];
            from = std::max(from, std::min(a, b));
            to = std::min(to, std::max(a, b));
        }
        return from <= to * (1.0 + 1e-12) ? from : HUGE_VAL;
    };
    struct Open { std::uint32_t node; double t; };
    Open open[64];
    int depth = 0;
    open[depth++] = {0, enters(nodes_[0])};
    while (depth) {
        const Open at = open[--depth];
        if (at.t > best.t) continue;
        const Node& n = nodes_[at.node];
        if (n.count) {
            for (std::uint32_t j = n.first; j < n.first + n.count; ++j) {
                const std::uint32_t t = order_[j];
                const double d = meets(origin, direction, {corner(t, 0), corner(t, 1), corner(t, 2)});
                if (d >= 0.0 && (d < best.t || (d == best.t && t < best.triangle))) best = {t, d};
            }
            continue;
        }
        const Open a{at.node + 1, enters(nodes_[at.node + 1])}, b{n.first, enters(nodes_[n.first])};
        const Open &near = a.t <= b.t ? a : b, &far = a.t <= b.t ? b : a;
        if (far.t < HUGE_VAL) open[depth++] = far;
        if (near.t < HUGE_VAL) open[depth++] = near;
    }
    return best;
}

} // namespace uzasset
