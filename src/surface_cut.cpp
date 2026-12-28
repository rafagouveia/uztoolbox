#include "uzasset/surface_cut.hpp"

#include "uzasset/hair.hpp"
#include "uzasset/surface_edit.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>

// The decisions (which side, which edge through which triangle) are exact signs of determinants, so both triangles of an edge decide alike
// and the net of the halves is closed whatever the rounding of the new points is. A tie (a point on the plane of the other) is no decision:
// then the tool moves a little and the whole cut is made again.
namespace uzasset {
namespace {

using D2 = fbx::Double2;
using D3 = fbx::Double3;
using Tri = std::array<std::uint32_t, 3>;
constexpr std::uint32_t kNone = UINT32_MAX;

struct Tie : std::runtime_error {
    using std::runtime_error::runtime_error;
};

Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
Vec3 unit(const Vec3& a) {
    const double n = length(a);
    return n > 1e-300 ? a * (1 / n) : Vec3{};
}
Vec3 vec(const D3& a) { return {a[0], a[1], a[2]}; }
D3 arr(const Vec3& a) { return {a.x, a.y, a.z}; }
double axis(const Vec3& a, int k) { return k == 0 ? a.x : k == 1 ? a.y : a.z; }

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) { return a < b ? std::uint64_t(a) << 32 | b : std::uint64_t(b) << 32 | a; }

struct Sets {
    std::vector<std::uint32_t> up;
    explicit Sets(std::size_t n) : up(n) { std::iota(up.begin(), up.end(), 0u); }
    std::uint32_t root(std::uint32_t a) {
        while (up[a] != a) a = up[a] = up[up[a]];
        return a;
    }
    void join(std::uint32_t a, std::uint32_t b) {
        a = root(a), b = root(b);
        if (a != b) up[std::max(a, b)] = std::min(a, b);
    }
};

struct Box {
    Vec3 low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
    void add(const Vec3& p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    bool meets(const Box& o) const { return low.x <= o.high.x && o.low.x <= high.x && low.y <= o.high.y && o.low.y <= high.y && low.z <= o.high.z && o.low.z <= high.z; }
    bool holds(const Vec3& p) const { return low.x <= p.x && p.x <= high.x && low.y <= p.y && p.y <= high.y && low.z <= p.z && p.z <= high.z; }
};

// One of the two surfaces: triangles over places.
struct Side {
    std::vector<Vec3> at;
    std::vector<Tri> tri;
    Box box(std::size_t t) const {
        Box b;
        for (const std::uint32_t p : tri[t]) b.add(at[p]);
        return b;
    }
};

struct BoxTree {
    struct Node {
        Box box;
        std::uint32_t first{}, count{};  // count 0: the children are the next node and `first`
    };
    std::vector<Node> nodes;
    std::vector<std::uint32_t> order;
    std::vector<Box> boxes;
    explicit BoxTree(const Side& s) : order(s.tri.size()) {
        std::iota(order.begin(), order.end(), 0u);
        for (std::size_t t = 0; t < s.tri.size(); ++t) boxes.push_back(s.box(t));
        build(0, static_cast<std::uint32_t>(order.size()));
    }
    std::uint32_t build(std::uint32_t first, std::uint32_t count) {
        const std::uint32_t me = static_cast<std::uint32_t>(nodes.size());
        nodes.emplace_back();
        Box box, centres;
        for (std::uint32_t i = first; i < first + count; ++i) {
            box.add(boxes[order[i]].low), box.add(boxes[order[i]].high);
            centres.add((boxes[order[i]].low + boxes[order[i]].high) * .5);
        }
        nodes[me].box = box;
        if (count <= 4) {
            nodes[me].first = first, nodes[me].count = count;
            return me;
        }
        const Vec3 size = centres.high - centres.low;
        const int k = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
        const auto from = order.begin() + first;
        std::nth_element(from, from + count / 2, from + count, [&](std::uint32_t a, std::uint32_t b) { return axis(boxes[a].low, k) + axis(boxes[a].high, k) < axis(boxes[b].low, k) + axis(boxes[b].high, k); });
        build(first, count / 2);
        const std::uint32_t right = build(first + count / 2, count - count / 2);
        nodes[me].first = right;
        return me;
    }
    template <class See> void visit(const Box& box, const See& see) const {
        std::uint32_t stack[64], n = 0;
        stack[n++] = 0;
        while (n) {
            const std::uint32_t i = stack[--n];
            const Node& node = nodes[i];
            if (!node.box.meets(box)) continue;
            if (node.count) {
                for (std::uint32_t k = node.first; k < node.first + node.count; ++k)
                    if (boxes[order[k]].meets(box)) see(order[k]);
            } else {
                stack[n++] = node.first, stack[n++] = i + 1;
            }
        }
    }
};

// ---- triangles of a polygon with holes, every corner kept ----

struct Flat {
    std::vector<std::uint32_t> ids;  // of a ring, the surface on its left
    std::vector<D2> at;
};
double turn(const D2& a, const D2& b, const D2& c) { return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]); }
double area(const Flat& f) {
    double sum = 0;
    for (std::size_t i = 0, n = f.at.size(); i < n; ++i) sum += turn(f.at[0], f.at[i], f.at[(i + 1) % n]);
    return sum / 2;
}
bool holds(const Flat& f, const D2& p) {
    bool in = false;
    for (std::size_t i = 0, n = f.at.size(); i < n; ++i) {
        const D2 &a = f.at[i], &b = f.at[(i + 1) % n];
        if ((a[1] > p[1]) != (b[1] > p[1]) && p[0] < a[0] + (p[1] - a[1]) / (b[1] - a[1]) * (b[0] - a[0])) in = !in;
    }
    return in;
}
bool in_triangle(const D2& a, const D2& b, const D2& c, const D2& p) { return turn(a, b, p) >= 0 && turn(b, c, p) >= 0 && turn(c, a, p) >= 0; }

// The hole goes into the ring over a bridge from its rightmost corner (Eberly).
void bridge(Flat& ring, const Flat& hole) {
    const std::size_t n = ring.at.size(), m = hole.at.size();
    std::size_t h = 0;
    for (std::size_t i = 1; i < m; ++i)
        if (hole.at[i] > hole.at[h]) h = i;
    const D2 M = hole.at[h];
    std::size_t best = n;
    double x = std::numeric_limits<double>::max();
    for (std::size_t i = 0; i < n; ++i) {
        const D2 &a = ring.at[i], &b = ring.at[(i + 1) % n];
        if (!(a[1] <= M[1] && M[1] < b[1])) continue;  // the surface lies to the left of an edge that goes up
        const double at = a[0] + (M[1] - a[1]) / (b[1] - a[1]) * (b[0] - a[0]);
        if (at >= M[0] && at < x) x = at, best = a[0] > b[0] ? i : (i + 1) % n;
    }
    if (best == n) {  // only by rounding: the nearest corner
        double near = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < n; ++i)
            if (const double d = std::hypot(ring.at[i][0] - M[0], ring.at[i][1] - M[1]); d < near) near = d, best = i;
    } else {
        const D2 I{x, M[1]}, P = ring.at[best];
        const bool over = P[1] > M[1];
        double slope = std::numeric_limits<double>::max(), far = slope;
        const auto open = [&](std::size_t i) {  // M lies in the corner of the ring at i
            const D2 &a = ring.at[(i + n - 1) % n], &b = ring.at[i], &c = ring.at[(i + 1) % n];
            return turn(a, b, c) > 0 ? turn(a, b, M) > 0 && turn(b, c, M) > 0 : turn(a, b, M) > 0 || turn(b, c, M) > 0;
        };
        for (std::size_t i = 0; i < n; ++i) {
            const D2& q = ring.at[i];
            if (q[0] < M[0] || !(q == P || (over ? in_triangle(M, I, P, q) : in_triangle(M, P, I, q))) || !open(i)) continue;
            const double s = std::abs(q[1] - M[1]) / std::max(q[0] - M[0], 1e-300);
            if (s < slope || s == slope && q[0] < far) slope = s, far = q[0], best = i;
        }
    }
    Flat out;
    const auto put = [&](const Flat& from, std::size_t i) { out.ids.push_back(from.ids[i]), out.at.push_back(from.at[i]); };
    for (std::size_t i = 0; i <= best; ++i) put(ring, i);
    for (std::size_t i = 0; i <= m; ++i) put(hole, (h + i) % m);
    for (std::size_t i = best; i < n; ++i) put(ring, i);
    ring = std::move(out);
}

// Always two triangles fewer than corners, also where rounding left no good ear.
void clip_ears(const Flat& ring, std::vector<Tri>& out) {
    const std::uint32_t n = static_cast<std::uint32_t>(ring.at.size());
    if (n < 3) return;
    std::vector<std::uint32_t> before(n), after(n);
    for (std::uint32_t i = 0; i < n; ++i) before[i] = (i + n - 1) % n, after[i] = (i + 1) % n;
    const auto bend = [&](std::uint32_t i) { return turn(ring.at[before[i]], ring.at[i], ring.at[after[i]]); };
    // The corners that turn inwards, in a grid: only they can lie in an ear.
    D2 low = ring.at[0], high = low;
    for (const D2& p : ring.at) low = {std::min(low[0], p[0]), std::min(low[1], p[1])}, high = {std::max(high[0], p[0]), std::max(high[1], p[1])};
    const int cells = std::clamp(static_cast<int>(std::sqrt(n / 2.0)), 1, 512);
    const auto cell = [&](double v, int k) { return std::clamp(static_cast<int>((v - low[k]) / std::max(high[k] - low[k], 1e-300) * cells), 0, cells - 1); };
    std::vector<std::vector<std::uint32_t>> grid(static_cast<std::size_t>(cells) * cells);
    std::vector<std::uint8_t> inward(n), gone(n);
    for (std::uint32_t i = 0; i < n; ++i)
        if ((inward[i] = bend(i) <= 0)) grid[static_cast<std::size_t>(cell(ring.at[i][1], 1)) * cells + cell(ring.at[i][0], 0)].push_back(i);
    const auto free = [&](std::uint32_t i) {
        const D2 &a = ring.at[before[i]], &b = ring.at[i], &c = ring.at[after[i]];
        const int x0 = cell(std::min({a[0], b[0], c[0]}), 0), x1 = cell(std::max({a[0], b[0], c[0]}), 0), y0 = cell(std::min({a[1], b[1], c[1]}), 1), y1 = cell(std::max({a[1], b[1], c[1]}), 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                for (const std::uint32_t q : grid[static_cast<std::size_t>(y) * cells + x])
                    if (!gone[q] && inward[q] && ring.at[q] != a && ring.at[q] != b && ring.at[q] != c && in_triangle(a, b, c, ring.at[q])) return false;
        return true;
    };
    const auto shape = [&](std::uint32_t i) {  // 0 for a needle, about 0.87 for equal sides
        const D2 &a = ring.at[before[i]], &b = ring.at[i], &c = ring.at[after[i]];
        const auto s = [](const D2& p, const D2& q) { return (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]); };
        const double longest = std::max({s(a, b), s(b, c), s(c, a)});
        return longest > 0 ? turn(a, b, c) / longest : 0;
    };
    constexpr std::array<double, 5> least{.3, .1, .01, 1e-9, 0};
    std::uint32_t left = n, at = 0, missed = 0;
    for (std::size_t level = 0; left > 3;) {
        bool ear = level == least.size();
        if (ear) {  // no ear left: the flattest corner goes
            std::uint32_t i = at, flattest = at;
            for (double small = std::numeric_limits<double>::max(); (i = after[i]) != at;)
                if (const double b = std::abs(bend(i)); b < small) small = b, flattest = i;
            at = flattest, level = 0;
        } else {
            ear = shape(at) > least[level] && free(at);
        }
        if (!ear) {
            at = after[at];
            if (++missed >= left) ++level, missed = 0;
            continue;
        }
        const std::uint32_t a = before[at], c = after[at];
        out.push_back({ring.ids[a], ring.ids[at], ring.ids[c]});
        gone[at] = 1, after[a] = c, before[c] = a, --left, missed = 0;
        for (const std::uint32_t i : {a, c}) {
            const bool now = bend(i) <= 0;
            if (now && !inward[i]) grid[static_cast<std::size_t>(cell(ring.at[i][1], 1)) * cells + cell(ring.at[i][0], 0)].push_back(i);
            inward[i] = now;
        }
        at = after[c];
    }
    while (gone[at]) at = (at + 1) % n;
    out.push_back({ring.ids[before[at]], ring.ids[at], ring.ids[after[at]]});
}

// ---- the crossings ----

struct Cut {  // a new place: an edge of one side through a triangle of the other
    bool of_mesh{};  // the edge is one of the mesh
    std::uint32_t low{}, high{}, triangle{};
    double t{};  // from low to high
    bool goes_in{};  // from low to high the edge goes into the other surface
};
struct Segment {
    std::uint32_t from, to;  // in the triangle of the mesh the tool lies on its left; in that of the tool the other way round
    std::uint32_t mesh, tool;
};

int above(const Side& s, const Tri& t, const Vec3& p) { return -orient3d_sign(s.at[t[0]], s.at[t[1]], s.at[t[2]], p); }

class Crossing {
public:
    Side a, b;  // mesh, tool
    std::vector<Cut> cuts;
    std::vector<Vec3> at;  // of the cuts
    std::vector<Segment> segments;

    void find() {
        const BoxTree tree(b);
        for (std::uint32_t t = 0; t < a.tri.size(); ++t)
            tree.visit(a.box(t), [&](std::uint32_t u) { pair(t, u); });
        fallen_together();
    }

private:
    struct Key {
        std::uint64_t edge;
        std::uint32_t triangle;
        bool of_mesh;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key& k) const { return std::hash<std::uint64_t>{}(k.edge * 0x9E3779B97F4A7C15ull ^ (std::uint64_t(k.triangle) * 2 + (k.of_mesh ? 1 : 0)) * 0xC2B2AE3D27D4EB4Full); }
    };
    std::unordered_map<Key, std::uint32_t, Hash> known_;

    // The signs are exact, the places are rounded: a surface that passes a corner by 1e-17 m would leave several points on one place.
    void fallen_together() const {
        constexpr double kNear = 1e-9, kCell = 4e-9;
        for (std::size_t i = 0; i < cuts.size(); ++i) {
            const Side& e = cuts[i].of_mesh ? a : b;
            if (length(at[i] - e.at[cuts[i].low]) < kNear || length(at[i] - e.at[cuts[i].high]) < kNear) throw Tie("the cut passes a corner");
        }
        const auto cell = [](const Vec3& p) {
            std::uint64_t h = 0;
            for (int k = 0; k < 3; ++k) h = (h ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(axis(p, k) / kCell)))) * 0x9E3779B97F4A7C15ull, h ^= h >> 29;
            return h;
        };
        std::unordered_multimap<std::uint64_t, std::uint32_t> seen;
        seen.reserve(at.size());
        for (std::uint32_t i = 0; i < at.size(); ++i) {
            for (int k = 0; k < 8; ++k) {
                const auto [first, last] = seen.equal_range(cell(at[i] + Vec3{k & 1 ? kNear : -kNear, k & 2 ? kNear : -kNear, k & 4 ? kNear : -kNear}));
                for (auto j = first; j != last; ++j)
                    if (length(at[i] - at[j->second]) < kNear) throw Tie("two points of the cut fall together");
            }
            seen.emplace(cell(at[i]), i);
        }
    }

    // Whether the edge p-q goes through the triangle; `p_above`, `q_above`: the sides of its ends.
    static bool through(const Side& edge, std::uint32_t p, std::uint32_t q, const Side& face, const Tri& t, int p_above, int q_above) {
        if (p_above == q_above && p_above != 0) return false;
        int more = 0, less = 0;
        for (int k = 0; k < 3; ++k) {
            const int s = orient3d_sign(edge.at[p], edge.at[q], face.at[t[k]], face.at[t[(k + 1) % 3]]);
            more += s > 0, less += s < 0;
        }
        if (more && less) return false;
        if (p_above == 0 || q_above == 0 || more + less < 3) throw Tie("a point lies on a face or an edge of the other surface");
        return true;
    }
    std::uint32_t cut(bool of_mesh, std::uint32_t p, std::uint32_t q, std::uint32_t triangle, bool p_above) {
        const auto [entry, fresh] = known_.try_emplace(Key{edge_key(p, q), triangle, of_mesh}, static_cast<std::uint32_t>(cuts.size()));
        if (!fresh) return entry->second;
        const Side &e = of_mesh ? a : b, &f = of_mesh ? b : a;
        if (p > q) std::swap(p, q), p_above = !p_above;
        const Tri& t = f.tri[triangle];
        const Vec3 n = cross(f.at[t[1]] - f.at[t[0]], f.at[t[2]] - f.at[t[0]]);
        const double dp = std::abs(dot(n, e.at[p] - f.at[t[0]])), dq = std::abs(dot(n, e.at[q] - f.at[t[0]]));
        const double s = dp + dq > 0 ? dp / (dp + dq) : .5;
        cuts.push_back({of_mesh, p, q, triangle, s, p_above});
        at.push_back(e.at[p] * (1 - s) + e.at[q] * s);
        return entry->second;
    }
    void pair(std::uint32_t ta, std::uint32_t tb) {
        const Tri &A = a.tri[ta], &B = b.tri[tb];
        std::array<int, 3> sa, sb;
        for (int k = 0; k < 3; ++k) sa[k] = above(b, B, a.at[A[k]]);
        if (sa[0] && sa[0] == sa[1] && sa[1] == sa[2]) return;
        for (int k = 0; k < 3; ++k) sb[k] = above(a, A, b.at[B[k]]);
        if (sb[0] && sb[0] == sb[1] && sb[1] == sb[2]) return;
        std::uint32_t from = kNone, to = kNone;
        int found = 0;
        for (int k = 0; k < 3; ++k) {
            const int l = (k + 1) % 3;
            if (through(a, A[k], A[l], b, B, sa[k], sa[l])) ++found, (sa[k] > 0 ? to : from) = cut(true, A[k], A[l], tb, sa[k] > 0);
            if (through(b, B[k], B[l], a, A, sb[k], sb[l])) ++found, (sb[k] > 0 ? from : to) = cut(false, B[k], B[l], ta, sb[k] > 0);
        }
        if (!found) return;
        if (found != 2 || from == kNone || to == kNone) throw Tie("two triangles meet in no plain line");
        segments.push_back({from, to, ta, tb});
    }
};

using OnEdge = std::unordered_map<std::uint64_t, std::vector<std::uint32_t>>;

// The cuts of one side on its edges, in order from the lower place to the higher one.
OnEdge edges_with_cuts(const Crossing& x, bool of_mesh, const std::vector<std::uint32_t>& cuts) {
    OnEdge out;
    for (const std::uint32_t c : cuts)
        if (x.cuts[c].of_mesh == of_mesh) out[edge_key(x.cuts[c].low, x.cuts[c].high)].push_back(c);
    for (auto& [key, list] : out) {
        std::sort(list.begin(), list.end(), [&](std::uint32_t p, std::uint32_t q) { return x.cuts[p].t != x.cuts[q].t ? x.cuts[p].t < x.cuts[q].t : x.cuts[p].triangle < x.cuts[q].triangle; });
        for (std::size_t i = 1; i < list.size(); ++i)
            if (x.cuts[list[i]].goes_in == x.cuts[list[i - 1]].goes_in) throw Tie(of_mesh ? "the tool crosses itself where the cut goes through" : "the mesh crosses itself where the tool goes through");
    }
    return out;
}

double winding(const Vec3& p, const Side& s, const std::vector<std::uint32_t>& triangles) {
    double sum = 0;
    for (const std::uint32_t t : triangles) {
        const Vec3 a = s.at[s.tri[t][0]] - p, b = s.at[s.tri[t][1]] - p, c = s.at[s.tri[t][2]] - p;
        const double la = length(a), lb = length(b), lc = length(c);
        sum += std::atan2(dot(a, cross(b, c)), la * lb * lc + dot(a, b) * lc + dot(b, c) * la + dot(c, a) * lb);
    }
    return sum / (2 * std::numbers::pi);
}

// Per place: 1 inside the other surface, 0 outside, 2: no cut in its shell, still to be asked.
std::vector<std::uint8_t> sides_of_places(const Side& s, const std::vector<std::uint32_t>& triangles, const Crossing& x, const OnEdge& on) {
    Sets same(s.at.size());
    for (const std::uint32_t t : triangles)
        for (int k = 0; k < 3; ++k)
            if (const std::uint32_t p = s.tri[t][k], q = s.tri[t][(k + 1) % 3]; !on.contains(edge_key(p, q))) same.join(p, q);
    std::vector<std::uint8_t> known(s.at.size(), 2);
    const auto say = [&](std::uint32_t place, bool in) {
        std::uint8_t& k = known[same.root(place)];
        if (k != 2 && (k == 1) != in) throw Tie("a surface crosses itself where the cut goes through");
        k = in;
    };
    for (const auto& [key, list] : on) {
        say(static_cast<std::uint32_t>(key >> 32), !x.cuts[list.front()].goes_in);
        say(static_cast<std::uint32_t>(key), x.cuts[list.back()].goes_in);
    }
    std::vector<std::uint8_t> out(s.at.size());
    for (std::uint32_t p = 0; p < out.size(); ++p) out[p] = known[same.root(p)];
    return out;
}

// ---- a crossed triangle in its regions ----

struct Region2 {
    bool in{};
    std::vector<Tri> triangles;  // of point numbers: places, then cuts from `cuts_from`
};

// `segments`: from, to, with the other surface's inside on their left. `only_in`: the other regions are not wanted.
std::vector<Region2> regions(const Side& s, const Tri& t, const std::vector<std::uint8_t>& inside, const Crossing& x, const OnEdge& on, const std::vector<std::array<std::uint32_t, 2>>& segments,
                             std::uint32_t cuts_from, bool only_in) {
    const Vec3 n = cross(s.at[t[1]] - s.at[t[0]], s.at[t[2]] - s.at[t[0]]);
    const Vec3 size{std::abs(n.x), std::abs(n.y), std::abs(n.z)};
    const int drop = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
    const double flip = axis(n, drop) < 0 ? -1 : 1;
    const Vec3 origin = segments.empty() ? s.at[t[0]] : x.at[segments[0][0]];
    const auto flat = [&](std::uint32_t id) {
        const Vec3 p = (id < cuts_from ? s.at[id] : x.at[id - cuts_from]) - origin;
        return D2{axis(p, (drop + 1) % 3) * flip, axis(p, (drop + 2) % 3)};
    };
    // Round the triangle, with the cuts on its edges.
    std::vector<std::uint32_t> round;
    std::unordered_map<std::uint32_t, std::size_t> place;
    for (int k = 0; k < 3; ++k) {
        round.push_back(t[k]);
        const auto found = on.find(edge_key(t[k], t[(k + 1) % 3]));
        if (found == on.end()) continue;
        std::vector<std::uint32_t> list = found->second;
        if (t[k] > t[(k + 1) % 3]) std::reverse(list.begin(), list.end());
        for (const std::uint32_t c : list) place[c] = round.size(), round.push_back(cuts_from + c);
    }
    // Which segment follows another: at a place inside the triangle there is one in and one out, or several where an edge has more faces.
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> leaving;
    for (std::size_t i = 0; i < segments.size(); ++i) leaving[segments[i][0]].push_back(i);
    std::vector<std::uint8_t> used(segments.size());
    const auto follow = [&](std::size_t i) {
        const auto found = leaving.find(segments[i][1]);
        std::size_t best = SIZE_MAX;
        double least = 1e300;
        if (found != leaving.end())
            for (const std::size_t j : found->second) {
                if (used[j]) continue;
                double angle = 0;
                if (found->second.size() > 1) {
                    const D2 p = flat(cuts_from + segments[i][0]), q = flat(cuts_from + segments[i][1]), r = flat(cuts_from + segments[j][1]);
                    angle = std::atan2(p[1] - q[1], p[0] - q[0]) - std::atan2(r[1] - q[1], r[0] - q[0]);  // the first way to the left
                    if (angle <= 0) angle += 2 * std::numbers::pi;
                }
                if (angle < least) least = angle, best = j;
            }
        return best;
    };
    struct Chain {
        std::vector<std::uint32_t> ids;
    };
    std::unordered_map<std::uint32_t, Chain> starts, ends;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (!place.contains(segments[i][0])) continue;
        Chain chain{{segments[i][0]}};
        for (std::size_t j = i;;) {
            used[j] = 1;
            chain.ids.push_back(segments[j][1]);
            if (place.contains(segments[j][1])) break;
            if ((j = follow(j)) == SIZE_MAX) throw Tie("a cut line ends inside a face");
        }
        ends[chain.ids.back()] = chain;
        starts[chain.ids.front()] = std::move(chain);
    }
    if (starts.size() + ends.size() != place.size()) throw Tie("a cut line does not start at an edge");
    struct Ring {
        Flat flat;
        bool in{};
        double size{};
        std::vector<Flat> holes;
    };
    std::vector<Ring> rings;
    const auto put = [&](Flat& f, std::uint32_t id) { f.ids.push_back(id), f.at.push_back(flat(id)); };
    std::vector<std::uint8_t> done(round.size());
    const auto walk = [&](std::size_t from, bool in) {
        Ring ring;
        ring.in = in;
        std::size_t i = from;
        do {
            if (done[i]) throw Tie("the regions of a face do not close");
            done[i] = 1;
            put(ring.flat, round[i]);
            if (round[i] < cuts_from) {
                if ((inside[round[i]] == 1) != in) throw Tie("a corner lies on the wrong side");
            } else if (i != from) {  // the region ends here: along the cut line to its other end
                const auto& side = in ? starts : ends;
                const auto found = side.find(round[i] - cuts_from);
                if (found == side.end()) throw Tie("the cuts of an edge do not take turns");
                std::vector<std::uint32_t> ids = found->second.ids;
                if (!in) std::reverse(ids.begin(), ids.end());
                for (std::size_t k = 1; k + 1 < ids.size(); ++k) put(ring.flat, cuts_from + ids[k]);
                i = place.at(ids.back());
                if (i == from) break;
                if (done[i]) throw Tie("the regions of a face do not close");
                done[i] = 1;
                put(ring.flat, round[i]);
            }
            i = (i + 1) % round.size();
        } while (i != from);
        rings.push_back(std::move(ring));
    };
    if (place.empty()) {
        if (inside[t[0]] != inside[t[1]] || inside[t[1]] != inside[t[2]]) throw Tie("a face without a cut has corners on both sides");
        if (!only_in || inside[t[0]]) walk(0, inside[t[0]]);
    } else {
        for (const auto& [id, chain] : ends) if (!done[place[id]]) walk(place[id], true);
        std::fill(done.begin(), done.end(), std::uint8_t{});
        if (!only_in)
            for (const auto& [id, chain] : starts) if (!done[place[id]]) walk(place[id], false);
    }
    // Closed lines within the face.
    std::vector<Ring> loops;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (used[i]) continue;
        Ring loop;
        const std::uint32_t first = segments[i][0];
        for (std::size_t j = i;;) {
            used[j] = 1;
            put(loop.flat, cuts_from + segments[j][0]);
            if (segments[j][1] == first) break;
            if ((j = follow(j)) == SIZE_MAX) throw Tie("a cut line does not close");
        }
        loop.size = area(loop.flat), loop.in = loop.size > 0;
        loops.push_back(std::move(loop));
    }
    const auto turned = [](Flat f) {
        std::reverse(f.ids.begin(), f.ids.end()), std::reverse(f.at.begin(), f.at.end());
        return f;
    };
    for (Ring& ring : rings) ring.size = std::abs(area(ring.flat));
    for (const Ring& loop : loops)
        if (!only_in || loop.in) rings.push_back({loop.in ? loop.flat : turned(loop.flat), loop.in, std::abs(loop.size), {}});
    for (const Ring& loop : loops) {  // each is also a hole in what lies round it
        const bool round_it = !loop.in;
        if (only_in && !round_it) continue;
        Ring* parent = nullptr;
        for (Ring& ring : rings)
            if (ring.in == round_it && ring.size > std::abs(loop.size) && (!parent || ring.size < parent->size) && holds(ring.flat, loop.flat.at[0])) parent = &ring;
        if (parent) parent->holes.push_back(round_it ? loop.flat : turned(loop.flat));
        else if (only_in) rings.push_back({loop.flat, true, std::abs(loop.size), {}});  // a hollow that comes out of its shell
        else throw Tie("a closed cut line lies in no region");
    }
    std::vector<Region2> out;
    for (Ring& ring : rings) {
        Region2 region{ring.in, {}};
        std::sort(ring.holes.begin(), ring.holes.end(), [](const Flat& p, const Flat& q) { return *std::max_element(p.at.begin(), p.at.end()) > *std::max_element(q.at.begin(), q.at.end()); });
        for (const Flat& hole : ring.holes) bridge(ring.flat, hole);
        clip_ears(ring.flat, region.triangles);
        out.push_back(std::move(region));
    }
    return out;
}

// ---- the mesh as triangles and the halves as meshes ----

struct Source {
    Side side;
    std::vector<std::array<std::uint32_t, 3>> corner;  // per triangle, the corners of the document
    std::vector<std::uint32_t> face, first;             // per triangle its polygon; per polygon its first triangle, one more at the end
    std::vector<std::uint32_t> place;                   // per polygon that of its first corner
};
Source triangles_with_corners(const fbx::Mesh& mesh, const JoinedPlaces& skin) {
    Source s;
    for (const std::uint32_t v : skin.vertex) s.side.at.push_back(vec(mesh.positions[v]));
    for (std::uint32_t f = 0; f < mesh.face_count(); ++f) {
        s.first.push_back(static_cast<std::uint32_t>(s.side.tri.size()));
        const std::uint32_t first = mesh.face_offsets[f], n = mesh.face_offsets[f + 1] - first;
        s.place.push_back(skin.place[mesh.corners[first]]);
        const auto p = [&](std::uint32_t k) { return s.side.at[skin.place[mesh.corners[first + k % n]]]; };
        std::uint32_t from = 0;
        if (n == 4 && dot(cross(p(2) - p(0), p(1) - p(0)), cross(p(2) - p(0), p(3) - p(0))) > 0) from = 1;  // the diagonal that keeps the quad whole
        std::vector<Tri> split;
        if (n <= 4) {
            for (std::uint32_t k = 1; k + 1 < n; ++k) split.push_back({first + from, first + (from + k) % n, first + (from + k + 1) % n});
        } else {  // a fan would lie over itself in a corner that turns inwards
            Vec3 normal{};
            for (std::uint32_t k = 1; k + 1 < n; ++k) normal = normal + cross(p(k) - p(0), p(k + 1) - p(0));
            const Vec3 size{std::abs(normal.x), std::abs(normal.y), std::abs(normal.z)};
            const int drop = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
            const double flip = axis(normal, drop) < 0 ? -1 : 1;
            Flat ring;
            for (std::uint32_t k = 0; k < n; ++k) {
                const Vec3 q = p(k) - p(0);
                ring.ids.push_back(first + k), ring.at.push_back(D2{axis(q, (drop + 1) % 3) * flip, axis(q, (drop + 2) % 3)});
            }
            clip_ears(ring, split);
        }
        for (const Tri& c : split) {
            const Tri t{skin.place[mesh.corners[c[0]]], skin.place[mesh.corners[c[1]]], skin.place[mesh.corners[c[2]]]};
            if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;  // its two edges take each other away
            s.side.tri.push_back(t), s.corner.push_back(c), s.face.push_back(f);
        }
    }
    s.first.push_back(static_cast<std::uint32_t>(s.side.tri.size()));
    return s;
}

double six_volumes(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& o) { return dot(a - o, cross(b - o, c - o)); }

using Shares = std::array<double, 3>;

class Half {
public:
    Half(const fbx::Mesh& mesh, const Source& source, const CutTool& tool, const Vec3& origin, int cap_slot) : m_(mesh), s_(source), tool_(tool), origin_(origin), cap_slot_(cap_slot), kept_(mesh.positions.size(), kNone) {
        fbx::Mesh& o = out.mesh;
        o.name = mesh.name, o.node = mesh.node, o.materials = mesh.materials, o.properties = mesh.properties;
        o.face_offsets.push_back(0);
        for (const auto& l : mesh.uv_layers) o.uv_layers.push_back({l.name, {}});
        for (const auto& l : mesh.color_layers) o.color_layers.push_back({l.name, {}});
        for (const auto& a : mesh.attributes) o.attributes.push_back({a.name, a.domain, a.kind, {}});
        if (mesh.skin) o.skin.emplace().offsets.push_back(0);
    }
    CutHalf out;
    double folded{};

    void whole_face(std::uint32_t f) {
        for (std::uint32_t c = m_.face_offsets[f]; c < m_.face_offsets[f + 1]; ++c) corner(c, old_vertex(m_.corners[c]));
        face(f, false);
        for (std::uint32_t t = s_.first[f]; t < s_.first[f + 1]; ++t) volume(s_.side.at[s_.side.tri[t][0]], s_.side.at[s_.side.tri[t][1]], s_.side.at[s_.side.tri[t][2]]);
    }
    // A piece of the triangle t; per corner the place, the shares of the corners of t, and the cut (kNone: a corner of t).
    struct Point {
        Vec3 at;
        Shares share;
        std::uint32_t cut{kNone};
        std::uint32_t p{kNone}, q{kNone};  // the edge of the triangle it lies on, by corner; kNone: inside
    };
    void piece(std::uint32_t t, const std::array<Point, 3>& points) {
        for (const Point& p : points) {
            const auto& c = s_.corner[t];
            if (p.cut == kNone) {
                const int k = p.share[0] == 1 ? 0 : p.share[1] == 1 ? 1 : 2;
                corner(c[k], old_vertex(m_.corners[c[k]]));
                continue;
            }
            std::array<std::uint32_t, 3> key{p.cut, kNone, t};
            if (p.p != kNone) key = {p.cut, std::min(m_.corners[c[p.p]], m_.corners[c[p.q]]), std::max(m_.corners[c[p.p]], m_.corners[c[p.q]])};
            const auto [entry, fresh] = made_.try_emplace(key, static_cast<std::uint32_t>(out.mesh.positions.size()));
            if (fresh) mixed_vertex(p.at, t, p.share);
            mixed_corner(t, p.share, entry->second);
        }
        face(s_.face[t], true);
        ++out.cut_faces;
        volume(points[0].at, points[1].at, points[2].at);
        const Tri& whole = s_.side.tri[t];
        fold(points[0].at, points[1].at, points[2].at, cross(s_.side.at[whole[1]] - s_.side.at[whole[0]], s_.side.at[whole[2]] - s_.side.at[whole[0]]));
    }
    struct Donor {
        std::uint32_t triangle{};
        Shares share{};
    };
    // A triangle of the cap: ids that are the same for the same place, and where each corner takes its weights from.
    void cap(const std::array<std::uint32_t, 3>& ids, const std::array<Vec3, 3>& at, const std::array<Donor, 3>& donors, const std::array<D2, 3>& uv, const Vec3& normal, const Vec3& along) {
        fbx::Mesh& o = out.mesh;
        for (int k = 0; k < 3; ++k) {
            const auto [entry, fresh] = capped_.try_emplace(ids[k], static_cast<std::uint32_t>(o.positions.size()));
            const std::uint32_t v = entry->second;
            if (fresh) {
                mixed_vertex(at[k], donors[k].triangle, donors[k].share);
                if (!o.vertex_normals.empty()) o.vertex_normals.back() = {};
            }
            if (!o.vertex_normals.empty()) for (int i = 0; i < 3; ++i) o.vertex_normals[v][i] += axis(normal, i);
            o.corners.push_back(v);
            if (!m_.corner_normals.empty()) o.corner_normals.push_back(arr(normal));
            if (!m_.corner_tangents.empty()) o.corner_tangents.push_back({along.x, along.y, along.z, 1});
            for (auto& l : o.uv_layers) l.values.push_back(uv[k]);
            for (auto& l : o.color_layers) l.values.push_back({1, 1, 1, 1});
        }
        const std::uint32_t f = s_.face[donors[0].triangle];
        o.face_offsets.push_back(static_cast<std::uint32_t>(o.corners.size()));
        if (!m_.face_materials.empty() || cap_slot_ > 0) o.face_materials.push_back(cap_slot_ >= 0 ? static_cast<std::uint32_t>(cap_slot_) : m_.face_materials[f]);
        if (!m_.face_smooth.empty()) o.face_smooth.push_back(0);
        face_attributes(f);
        ++out.cap_faces;
        out.cap_area += length(cross(at[1] - at[0], at[2] - at[0])) / 2;
        volume(at[0], at[1], at[2]);
        fold(at[0], at[1], at[2], normal);
    }
    void finish() {
        for (const auto& [id, v] : capped_)
            if (!out.mesh.vertex_normals.empty()) out.mesh.vertex_normals[v] = arr(unit(vec(out.mesh.vertex_normals[v])));
        out.volume = sum_ / 6;
        out.edges = count_edges(out.mesh);
    }

private:
    const fbx::Mesh& m_;
    const Source& s_;
    const CutTool& tool_;
    Vec3 origin_;
    int cap_slot_;
    std::vector<std::uint32_t> kept_;
    std::map<std::array<std::uint32_t, 3>, std::uint32_t> made_;
    std::unordered_map<std::uint32_t, std::uint32_t> capped_;
    double sum_{};

    void volume(const Vec3& a, const Vec3& b, const Vec3& c) { sum_ += six_volumes(a, b, c, origin_); }
    void fold(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& normal) {
        const Vec3 n = cross(b - a, c - a);
        if (dot(n, normal) < 0) folded += length(n) / 2;
    }
    std::uint32_t old_vertex(std::uint32_t v) {
        if (kept_[v] != kNone) return kept_[v];
        fbx::Mesh& o = out.mesh;
        kept_[v] = static_cast<std::uint32_t>(o.positions.size());
        o.positions.push_back(m_.positions[v]);
        if (!m_.vertex_normals.empty()) o.vertex_normals.push_back(m_.vertex_normals[v]);
        for (std::size_t i = 0; i < m_.attributes.size(); ++i)
            if (m_.attributes[i].domain == fbx::Attribute::Domain::vertex) o.attributes[i].values.push_back(m_.attributes[i].values[v]);
        if (m_.skin) {
            o.skin->weights.insert(o.skin->weights.end(), m_.skin->weights.begin() + m_.skin->offsets[v], m_.skin->weights.begin() + m_.skin->offsets[v + 1]);
            o.skin->offsets.push_back(static_cast<std::uint32_t>(o.skin->weights.size()));
        }
        return kept_[v];
    }
    void mixed_vertex(const Vec3& at, std::uint32_t t, const Shares& share) {
        fbx::Mesh& o = out.mesh;
        o.positions.push_back(arr(at));
        std::array<std::uint32_t, 3> v;
        for (int k = 0; k < 3; ++k) v[k] = m_.corners[s_.corner[t][k]];
        const int most = static_cast<int>(std::max_element(share.begin(), share.end()) - share.begin());
        if (!m_.vertex_normals.empty()) {
            Vec3 n{};
            for (int k = 0; k < 3; ++k) n = n + vec(m_.vertex_normals[v[k]]) * share[k];
            o.vertex_normals.push_back(length(n) > 1e-9 ? arr(unit(n)) : m_.vertex_normals[v[most]]);
        }
        for (std::size_t i = 0; i < m_.attributes.size(); ++i) {
            const fbx::Attribute& a = m_.attributes[i];
            if (a.domain != fbx::Attribute::Domain::vertex) continue;
            o.attributes[i].values.push_back(a.kind == fbx::Attribute::Kind::real ? a.values[v[0]] * share[0] + a.values[v[1]] * share[1] + a.values[v[2]] * share[2] : a.values[v[most]]);
        }
        if (m_.skin) {
            std::map<std::uint32_t, double> sum;
            for (int k = 0; k < 3; ++k)
                for (std::uint32_t w = m_.skin->offsets[v[k]]; share[k] > 0 && w < m_.skin->offsets[v[k] + 1]; ++w) sum[m_.skin->weights[w].bone] += m_.skin->weights[w].weight * share[k];
            std::vector<fbx::SkinWeight> list;
            for (const auto& [bone, weight] : sum) if (weight > 0) list.push_back({bone, weight});
            std::sort(list.begin(), list.end(), [](const auto& p, const auto& q) { return p.weight != q.weight ? p.weight > q.weight : p.bone < q.bone; });
            if (list.size() > 8) list.resize(8);
            double all = 0;
            for (const auto& w : list) all += w.weight;
            for (auto& w : list) w.weight /= all;
            o.skin->weights.insert(o.skin->weights.end(), list.begin(), list.end());
            o.skin->offsets.push_back(static_cast<std::uint32_t>(o.skin->weights.size()));
        }
    }
    void corner(std::uint32_t c, std::uint32_t v) {
        fbx::Mesh& o = out.mesh;
        o.corners.push_back(v);
        if (!m_.corner_normals.empty()) o.corner_normals.push_back(m_.corner_normals[c]);
        if (!m_.corner_tangents.empty()) o.corner_tangents.push_back(m_.corner_tangents[c]);
        for (std::size_t i = 0; i < m_.uv_layers.size(); ++i) o.uv_layers[i].values.push_back(m_.uv_layers[i].values[c]);
        for (std::size_t i = 0; i < m_.color_layers.size(); ++i) o.color_layers[i].values.push_back(m_.color_layers[i].values[c]);
    }
    template <std::size_t N> static std::array<double, N> mixed(const std::vector<std::array<double, N>>& values, const std::array<std::uint32_t, 3>& c, const Shares& share) {
        std::array<double, N> out{};
        for (int k = 0; k < 3; ++k)
            for (std::size_t i = 0; i < N; ++i) out[i] += values[c[k]][i] * share[k];
        return out;
    }
    void mixed_corner(std::uint32_t t, const Shares& share, std::uint32_t v) {
        fbx::Mesh& o = out.mesh;
        const auto& c = s_.corner[t];
        const std::uint32_t most = c[std::max_element(share.begin(), share.end()) - share.begin()];
        o.corners.push_back(v);
        if (!m_.corner_normals.empty()) {
            const Vec3 n = vec(mixed(m_.corner_normals, c, share));
            o.corner_normals.push_back(length(n) > 1e-9 ? arr(unit(n)) : m_.corner_normals[most]);
        }
        if (!m_.corner_tangents.empty()) {
            const auto g = mixed(m_.corner_tangents, c, share);
            const Vec3 d = unit({g[0], g[1], g[2]});
            o.corner_tangents.push_back(length(d) > .5 ? fbx::Double4{d.x, d.y, d.z, m_.corner_tangents[most][3]} : m_.corner_tangents[most]);
        }
        for (std::size_t i = 0; i < m_.uv_layers.size(); ++i) o.uv_layers[i].values.push_back(mixed(m_.uv_layers[i].values, c, share));
        for (std::size_t i = 0; i < m_.color_layers.size(); ++i) o.color_layers[i].values.push_back(mixed(m_.color_layers[i].values, c, share));
    }
    void face(std::uint32_t f, bool) {
        fbx::Mesh& o = out.mesh;
        o.face_offsets.push_back(static_cast<std::uint32_t>(o.corners.size()));
        if (!m_.face_materials.empty() || cap_slot_ > 0) o.face_materials.push_back(m_.face_materials.empty() ? 0 : m_.face_materials[f]);
        if (!m_.face_smooth.empty()) o.face_smooth.push_back(m_.face_smooth[f]);
        face_attributes(f);
    }
    void face_attributes(std::uint32_t f) {
        for (std::size_t i = 0; i < m_.attributes.size(); ++i)
            if (m_.attributes[i].domain == fbx::Attribute::Domain::face) out.mesh.attributes[i].values.push_back(m_.attributes[i].values[f]);
    }
};

EdgeCount count_edges(const std::vector<Tri>& triangles, const std::vector<std::uint32_t>* offsets, const std::vector<std::uint32_t>* ring) {
    std::vector<std::uint64_t> edges;
    const auto put = [&](std::uint64_t a, std::uint64_t b) {
        if (a != b) edges.push_back(a < b ? a << 33 | b << 1 : b << 33 | a << 1 | 1);
    };
    edges.reserve(triangles.size() * 3 + (ring ? ring->size() : 0));
    for (const Tri& t : triangles) put(t[0], t[1]), put(t[1], t[2]), put(t[2], t[0]);
    if (ring)
        for (std::size_t f = 0; f + 1 < offsets->size(); ++f)
            for (std::uint32_t c = (*offsets)[f]; c < (*offsets)[f + 1]; ++c) put((*ring)[c], (*ring)[c + 1 < (*offsets)[f + 1] ? c + 1 : (*offsets)[f]]);
    std::sort(edges.begin(), edges.end());
    EdgeCount count;
    for (std::size_t i = 0; i < edges.size();) {
        std::size_t j = i, back = 0;
        for (; j < edges.size() && edges[j] >> 1 == edges[i] >> 1; ++j) back += edges[j] & 1;
        if (back * 2 != j - i) ++count.open;
        else if (j - i > 2) ++count.crowded;
        i = j;
    }
    return count;
}

} // namespace

EdgeCount count_edges(const fbx::Mesh& mesh) {
    const JoinedPlaces skin = join_places(mesh);
    std::vector<std::uint32_t> ring;
    ring.reserve(mesh.corners.size());
    for (const std::uint32_t v : mesh.corners) ring.push_back(skin.place[v]);
    return count_edges({}, &mesh.face_offsets, &ring);
}

CutTool plane_tool(const D3& point, const D3& normal, const fbx::Mesh& mesh) {
    const Vec3 n = unit(vec(normal));
    if (length(n) < .5) throw std::invalid_argument("the plane has no normal");
    Box box;
    for (const D3& p : mesh.positions) box.add(vec(p));
    const Vec3 middle = (box.low + box.high) * .5, on = middle - n * dot(middle - vec(point), n);
    const double far = 100 * (length(box.high - box.low) + length(middle - on) + 1e-6);
    const Vec3 u = unit(std::abs(n.z) < .9 ? cross(Vec3{0, 0, 1}, n) : cross(Vec3{0, 1, 0}, n)), v = cross(n, u);
    CutTool tool;
    tool.plane = true, tool.frame = {point, arr(u), arr(v)};
    for (int k = 0; k < 3; ++k) {  // not even with any axis
        const double a = .3 + k * 2 * std::numbers::pi / 3;
        tool.points.push_back(on + u * (far * std::cos(a)) + v * (far * std::sin(a)));
    }
    tool.points.push_back(on - n * far);
    tool.triangles = {{0, 1, 2}, {1, 0, 3}, {2, 1, 3}, {0, 2, 3}};
    return tool;
}

CutTool mesh_tool(const fbx::Mesh& mesh) {
    const JoinedPlaces skin = join_places(mesh);
    const Source s = triangles_with_corners(mesh, skin);
    if (s.side.tri.empty()) throw std::invalid_argument("the tool has no face");
    if (const EdgeCount e = count_edges(s.side.tri, nullptr, nullptr); e.open) throw std::invalid_argument("the tool is not closed: " + std::to_string(e.open) + " open edges");
    CutTool tool;
    double volume = 0;
    for (const Tri& t : s.side.tri) volume += six_volumes(s.side.at[t[0]], s.side.at[t[1]], s.side.at[t[2]], s.side.at[0]);
    if (volume <= 0) throw std::invalid_argument("the tool is turned inside out or has no volume");
    tool.points = s.side.at, tool.triangles = s.side.tri;
    if (!mesh.uv_layers.empty())
        for (const auto& c : s.corner) tool.uv.push_back({mesh.uv_layers[0].values[c[0]], mesh.uv_layers[0].values[c[1]], mesh.uv_layers[0].values[c[2]]});
    return tool;
}

namespace {

CutResult cut_once(const fbx::Mesh& mesh, const Source& source, const CutTool& tool, const Vec3& move, int cap_slot) {
    Crossing x;
    x.a = source.side, x.b.tri = tool.triangles;
    for (const Vec3& p : tool.points) x.b.at.push_back(p + move);
    x.find();
    const std::uint32_t from = static_cast<std::uint32_t>(x.a.at.size()), from_b = static_cast<std::uint32_t>(x.b.at.size());
    std::vector<std::uint32_t> all_a(x.a.tri.size()), all_b(x.b.tri.size()), all_cuts(x.cuts.size());
    std::iota(all_a.begin(), all_a.end(), 0u), std::iota(all_b.begin(), all_b.end(), 0u), std::iota(all_cuts.begin(), all_cuts.end(), 0u);

    // The shells of the mesh, a hollow with the shell round it.
    Sets shells(x.a.at.size());
    for (const Tri& t : x.a.tri) shells.join(t[0], t[1]), shells.join(t[1], t[2]);
    std::unordered_map<std::uint32_t, std::uint32_t> body_of_root;
    std::vector<std::vector<std::uint32_t>> body;  // triangles
    std::vector<std::uint32_t> body_of(x.a.tri.size());
    for (const std::uint32_t t : all_a) {
        const auto [entry, fresh] = body_of_root.try_emplace(shells.root(x.a.tri[t][0]), static_cast<std::uint32_t>(body.size()));
        if (fresh) body.emplace_back();
        body[body_of[t] = entry->second].push_back(t);
    }
    std::vector<Box> box(body.size());
    std::vector<double> volume(body.size());
    double whole = 0;
    const Vec3 origin = x.a.at[0];
    for (std::size_t i = 0; i < body.size(); ++i) {
        for (const std::uint32_t t : body[i]) {
            for (const std::uint32_t p : x.a.tri[t]) box[i].add(x.a.at[p]);
            volume[i] += six_volumes(x.a.at[x.a.tri[t][0]], x.a.at[x.a.tri[t][1]], x.a.at[x.a.tri[t][2]], x.a.at[x.a.tri[body[i][0]][0]]) / 6;
            whole += six_volumes(x.a.at[x.a.tri[t][0]], x.a.at[x.a.tri[t][1]], x.a.at[x.a.tri[t][2]], origin) / 6;
        }
    }
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (volume[i] >= 0) continue;
        std::size_t round_it = body.size();
        const Vec3 p = x.a.at[x.a.tri[body[i][0]][0]];
        for (std::size_t j = 0; j < body.size(); ++j)
            if (volume[j] > 0 && box[j].holds(p) && (round_it == body.size() || volume[j] < volume[round_it]) && winding(p, x.a, body[j]) > .5) round_it = j;
        if (round_it == body.size()) continue;
        for (const std::uint32_t t : body[i]) body_of[t] = static_cast<std::uint32_t>(round_it), body[round_it].push_back(t);
        body[i].clear();
    }

    // The mesh, seen from the tool.
    const OnEdge on_a = edges_with_cuts(x, true, all_cuts);
    std::vector<std::uint8_t> inside = sides_of_places(x.a, all_a, x, on_a);
    Box tool_box;
    for (const Vec3& p : x.b.at) tool_box.add(p);
    std::vector<std::uint8_t> shell_side(x.a.at.size(), 2);
    for (std::uint32_t p = 0; p < from; ++p)
        if (inside[p] == 2) {
            std::uint8_t& side = shell_side[shells.root(p)];
            if (side == 2) side = tool_box.holds(x.a.at[p]) && winding(x.a.at[p], x.b, all_b) > .5;
            inside[p] = side;
        }
    std::vector<std::vector<std::array<std::uint32_t, 2>>> lines_a(x.a.tri.size());
    for (const Segment& s : x.segments) lines_a[s.mesh].push_back({s.from, s.to});

    CutResult result;
    Half front(mesh, source, tool, origin, cap_slot), behind(mesh, source, tool, origin, cap_slot);
    std::vector<Half::Donor> donor(x.cuts.size(), {kNone, {}});
    const auto shares_of = [&](std::uint32_t t, std::uint32_t id) {
        const Tri& T = x.a.tri[t];
        if (id < from) return Half::Point{x.a.at[id], {double(id == T[0]), double(id == T[1]), double(id == T[2])}};
        const Cut& c = x.cuts[id - from];
        Half::Point p{x.at[id - from], {}, id - from};
        if (c.of_mesh) {
            for (int k = 0; k < 3; ++k) {
                if (T[k] == c.low) p.share[k] = 1 - c.t, p.p = k;
                if (T[k] == c.high) p.share[k] = c.t, p.q = k;
            }
        } else {
            const Vec3 a = x.a.at[T[0]], b = x.a.at[T[1]], d = x.a.at[T[2]], n = cross(b - a, d - a);
            const double all = dot(n, n);
            double sum = 0;
            for (int k = 0; k < 3; ++k) {
                const Vec3 q = x.a.at[T[(k + 1) % 3]], r = x.a.at[T[(k + 2) % 3]];
                sum += p.share[k] = all > 0 ? std::max(0.0, dot(cross(q - p.at, r - p.at), n) / all) : 1.0 / 3;
            }
            for (double& v : p.share) v /= sum;
        }
        return p;
    };
    for (std::uint32_t f = 0; f < mesh.face_count(); ++f) {
        bool cut = false;
        for (std::uint32_t t = source.first[f]; t < source.first[f + 1]; ++t) cut |= !lines_a[t].empty();
        if (!cut) {
            (inside[source.place[f]] ? behind : front).whole_face(f);
            continue;
        }
        for (std::uint32_t t = source.first[f]; t < source.first[f + 1]; ++t) {
            for (const auto& s : lines_a[t])
                for (const std::uint32_t c : s)
                    if (donor[c].triangle == kNone) donor[c] = {t, shares_of(t, from + c).share};
            for (const Region2& region : regions(x.a, x.a.tri[t], inside, x, on_a, lines_a[t], from, false))
                for (const Tri& piece : region.triangles) (region.in ? behind : front).piece(t, {shares_of(t, piece[0]), shares_of(t, piece[1]), shares_of(t, piece[2])});
        }
    }

    // The tool, seen from each body.
    std::vector<std::vector<std::uint32_t>> segments_of(body.size());
    for (std::uint32_t s = 0; s < x.segments.size(); ++s) segments_of[body_of[x.segments[s].mesh]].push_back(s);
    Sets tool_shells(x.b.at.size());
    for (const Tri& t : x.b.tri) tool_shells.join(t[0], t[1]), tool_shells.join(t[1], t[2]);
    for (std::uint32_t i = 0; i < body.size(); ++i) {
        if (body[i].empty()) continue;
        ++result.bodies;
        if (segments_of[i].empty() && !std::any_of(x.b.at.begin(), x.b.at.end(), [&](const Vec3& p) { return box[i].holds(p); })) continue;
        std::vector<std::uint32_t> cuts;
        std::vector<std::vector<std::array<std::uint32_t, 2>>> lines(x.b.tri.size());
        for (const std::uint32_t s : segments_of[i]) {
            const Segment& g = x.segments[s];
            lines[g.tool].push_back({g.to, g.from});
            cuts.push_back(g.from), cuts.push_back(g.to);
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        const OnEdge on_b = edges_with_cuts(x, false, cuts);
        std::vector<std::uint8_t> in = sides_of_places(x.b, all_b, x, on_b);
        std::vector<std::uint8_t> side(x.b.at.size(), 2);
        for (std::uint32_t p = 0; p < from_b; ++p)
            if (in[p] == 2) {
                std::uint8_t& s = side[tool_shells.root(p)];
                if (s == 2) s = box[i].holds(x.b.at[p]) && winding(x.b.at[p], x.a, body[i]) > .5;
                in[p] = s;
            }
        const auto place = [&](std::uint32_t id) { return id < from_b ? x.b.at[id] : x.at[id - from_b]; };
        std::unordered_map<std::uint32_t, Half::Donor> near;  // for corners of the tool within the body
        const auto donor_of = [&](std::uint32_t id) {
            if (id >= from_b) return donor[id - from_b];
            const auto [entry, fresh] = near.try_emplace(id);
            if (!fresh) return entry->second;
            double least = std::numeric_limits<double>::max();
            for (const std::uint32_t c : cuts)
                if (const double d = length(x.at[c] - x.b.at[id]); d < least) least = d, entry->second = donor[c];
            for (const std::uint32_t t : body[i]) {
                if (!cuts.empty()) break;
                if (const double d = length(x.a.at[x.a.tri[t][0]] - x.b.at[id]); d < least) least = d, entry->second = {t, {1, 0, 0}};
            }
            return entry->second;
        };
        bool touched = !cuts.empty();
        for (const std::uint32_t t : all_b) {
            const Tri& T = x.b.tri[t];
            if (lines[t].empty() && !in[T[0]]) continue;
            touched = true;
            const Vec3 a = x.b.at[T[0]], b = x.b.at[T[1]], c = x.b.at[T[2]], full = cross(b - a, c - a), n = unit(full);
            const Vec3 big{std::abs(n.x), std::abs(n.y), std::abs(n.z)};
            const int drop = big.x >= big.y && big.x >= big.z ? 0 : big.y >= big.z ? 1 : 2;
            const auto uv = [&](const Vec3& p) {
                if (tool.plane) return D2{dot(p - vec(tool.frame[0]), vec(tool.frame[1])), dot(p - vec(tool.frame[0]), vec(tool.frame[2]))};
                if (tool.uv.empty()) return D2{axis(p, (drop + 1) % 3) * (axis(n, drop) < 0 ? -1 : 1), axis(p, (drop + 2) % 3)};
                const double all = dot(full, full), s = dot(cross(c - b, p - b), full) / all, r = dot(cross(a - c, p - c), full) / all;
                D2 out;
                for (int k = 0; k < 2; ++k) out[k] = tool.uv[t][0][k] * s + tool.uv[t][1][k] * r + tool.uv[t][2][k] * (1 - s - r);
                return out;
            };
            Vec3 along = tool.plane ? vec(tool.frame[1]) : drop == 0 ? Vec3{0, 1, 0} : drop == 1 ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
            along = unit(along - n * dot(along, n));
            for (const Region2& region : regions(x.b, T, in, x, on_b, lines[t], from_b, true))
                for (const Tri& p : region.triangles) {
                    const std::array<Vec3, 3> at{place(p[0]), place(p[1]), place(p[2])};
                    const std::array<Half::Donor, 3> give{donor_of(p[0]), donor_of(p[1]), donor_of(p[2])};
                    const std::array<D2, 3> flat{uv(at[0]), uv(at[1]), uv(at[2])};
                    behind.cap(p, at, give, flat, n, along);
                    front.cap({p[2], p[1], p[0]}, {at[2], at[1], at[0]}, {give[2], give[1], give[0]}, {flat[2], flat[1], flat[0]}, n * -1, along);
                }
        }
        result.bodies_cut += touched;
    }
    front.finish(), behind.finish();
    result.folded_area = front.folded + behind.folded;
    result.front = std::move(front.out), result.behind = std::move(behind.out);
    result.volume = whole, result.points = x.cuts.size();
    return result;
}

} // namespace

CutResult cut_closed(const fbx::Mesh& mesh, const CutTool& tool, int cap_slot) {
    if (mesh.face_count() == 0) throw std::invalid_argument("the mesh has no face");
    const JoinedPlaces skin = join_places(mesh);
    const Source source = triangles_with_corners(mesh, skin);
    if (const EdgeCount e = count_edges(source.side.tri, nullptr, nullptr); e.open) throw std::invalid_argument("the mesh is not closed: " + std::to_string(e.open) + " open edges");
    constexpr std::array<Vec3, 5> moves{Vec3{}, Vec3{.61e-7, .37e-7, .83e-7}, Vec3{-.47e-7, .89e-7, -.29e-7}, Vec3{.93e-7, -.53e-7, -.71e-7}, Vec3{-.79e-7, -.67e-7, .43e-7}};
    std::string why;
    for (std::uint32_t i = 0; i < moves.size(); ++i) {
        try {
            CutResult result = cut_once(mesh, source, tool, moves[i], cap_slot);
            result.tries = i + 1, result.moved = length(moves[i]);
            return result;
        } catch (const Tie& tie) {
            why = tie.what();
        }
    }
    throw std::invalid_argument("no clean cut in " + std::to_string(moves.size()) + " tries: " + why);
}

} // namespace uzasset
