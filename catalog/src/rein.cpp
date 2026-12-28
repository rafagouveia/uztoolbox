#include "rein.hpp"

#include <numeric>
#include <unordered_map>

using namespace DirectX;

namespace catalog {
namespace {

using Ground = ReinModel::Ground;
using Corner = BodyMesh::Vertex;
constexpr int kJoints = ReinModel::kJoints, kSamples = ReinModel::kSamples;
constexpr float kNone = -9;
constexpr float kThick = .006f;          // half of the strap, and air
constexpr float kLeg = .085f;            // the leg of the rider, halfway round
constexpr float kDamp = 2.5f;            // a second, against the horse
constexpr float kRub = 14;               // a second, where it lies on something
constexpr float kTake = .25f, kFall = .6f, kSettle = .6f;   // seconds: to take it up, to fall free, to go over into the clip
constexpr float kPush = .02f;            // no further in one go
constexpr float kBend = .85f;            // leather does not fold: two links together are at least so long
constexpr int kSteps = 4, kRounds = 12;
constexpr std::size_t kGrounds = ReinModel::kGrounds;

Vec3 of(const float* v) { return {v[0], v[1], v[2]}; }
float part_of(int k) { return (k + .5f) / kSamples; }
float smooth(float t) { t = std::clamp(t, 0.f, 1.f); return t * t * (3 - 2 * t); }

struct Union {
    std::vector<std::uint32_t> to;
    explicit Union(std::size_t n) : to(n) { std::iota(to.begin(), to.end(), 0u); }
    std::uint32_t root(std::uint32_t i) { while (to[i] != i) i = to[i] = to[to[i]]; return i; }
    void join(std::uint32_t a, std::uint32_t b) { to[root(a)] = root(b); }
};

// The outermost surface over the grid; hair counts at what most of it reaches, not at the last strand.
struct Gather {
    Ground g;
    std::vector<std::vector<float>> hair;
    int u, v, out;
    float sign;
    Gather(int u_, int v_, int out_, float sign_, float u0, float u1, float v0, float v1) : u(u_), v(v_), out(out_), sign(sign_) {
        g.u0 = u0; g.v0 = v0;
        g.w = static_cast<int>((u1 - u0) / Ground::kCell) + 1;
        g.h = static_cast<int>((v1 - v0) / Ground::kCell) + 1;
        g.height.assign(g.w * g.h, kNone);
        g.skin.assign(g.w * g.h, -1);
        hair.resize(g.w * g.h);
    }
    template <class SkinOf> void triangle(const Corner* const t[3], bool strands, SkinOf&& skin_of) {
        float a[3], b[3], h[3];
        for (int k = 0; k < 3; ++k) a[k] = (t[k]->place[u] - g.u0) / Ground::kCell, b[k] = (t[k]->place[v] - g.v0) / Ground::kCell, h[k] = t[k]->place[out] * sign;
        const float area = (a[1] - a[0]) * (b[2] - b[0]) - (a[2] - a[0]) * (b[1] - b[0]);
        if (std::abs(area) < 1e-9f) return;
        const int i0 = std::max(0, static_cast<int>(std::ceil(std::min({a[0], a[1], a[2]})))), i1 = std::min(g.w - 1, static_cast<int>(std::floor(std::max({a[0], a[1], a[2]}))));
        const int j0 = std::max(0, static_cast<int>(std::ceil(std::min({b[0], b[1], b[2]})))), j1 = std::min(g.h - 1, static_cast<int>(std::floor(std::max({b[0], b[1], b[2]}))));
        for (int j = j0; j <= j1; ++j) for (int i = i0; i <= i1; ++i) {
            const float w1 = ((i - a[0]) * (b[2] - b[0]) - (a[2] - a[0]) * (j - b[0])) / area, w2 = ((a[1] - a[0]) * (j - b[0]) - (i - a[0]) * (b[1] - b[0])) / area, w0 = 1 - w1 - w2;
            if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
            const float height = h[0] * w0 + h[1] * w1 + h[2] * w2;
            if (height < 0) continue;
            const int cell = j * g.w + i;
            if (strands) { hair[cell].push_back(height); continue; }
            if (height <= g.height[cell]) continue;
            g.height[cell] = height;
            g.skin[cell] = skin_of(*t[w0 >= w1 && w0 >= w2 ? 0 : w1 >= w2 ? 1 : 2]);
        }
    }
    Ground done(int rim = 0) {
        for (std::size_t i = 0; i < hair.size(); ++i) {
            auto& h = hair[i];
            if (h.size() < 4 || g.skin[i] < 0) continue;       // hair beyond the body gives way
            const auto at = h.begin() + h.size() / 2;
            std::nth_element(h.begin(), at, h.end());
            g.height[i] = std::max(g.height[i], std::min(*at, g.height[i] + .03f));
        }
        for (; rim > 0; --rim) {                               // a rim about it: under the edge of a cheek is not free
            const auto height = g.height;
            const auto skin = g.skin;
            for (int j = 0; j < g.h; ++j) for (int i = 0; i < g.w; ++i) if (skin[j * g.w + i] < 0) for (const auto [a, b] : {std::pair{0, 1}, {0, -1}, {1, 0}, {-1, 0}}) {
                if (i + a < 0 || i + a >= g.w || j + b < 0 || j + b >= g.h) continue;
                const int from = (j + b) * g.w + i + a, to = j * g.w + i;
                if (skin[from] >= 0 && height[from] > g.height[to]) g.height[to] = height[from], g.skin[to] = skin[from];
            }
        }
        return std::move(g);
    }
};

XMMATRIX matrix(const Matrix34& m) {
    const auto row = [&](int i) { return XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(m.m[i])); };
    return XMMatrixTranspose(XMMATRIX(row(0), row(1), row(2), XMVectorSet(0, 0, 0, 1)));
}
Vec3 through(const Vec3& p, FXMMATRIX m) { XMFLOAT3 o; XMStoreFloat3(&o, XMVector3Transform(XMVectorSet(p.x, p.y, p.z, 1), m)); return {o.x, o.y, o.z}; }
Vec3 turned_by(const Vec3& p, FXMMATRIX m) { XMFLOAT3 o; XMStoreFloat3(&o, XMVector3TransformNormal(XMVectorSet(p.x, p.y, p.z, 0), m)); return {o.x, o.y, o.z}; }

struct Plane { Vec3 n; float d = 0; bool on = false; };

// How deep a point is under one ground, and the plane on it. axis: 0 out to the side (sign: which), 1 up;
// up, it may also go out before or behind something that stands up: to the side where the hands are.
float depth_in(const ReinModel& r, const Ground& g, int axis, float sign, const Vec3& p, const std::vector<XMFLOAT4X4>& bones, const std::vector<XMFLOAT4X4>& undo, int& last, Plane& plane, const Vec3* hands = nullptr) {
    const auto cell_at = [&](const Vec3& q, float& fu, float& fv) {
        const float a = ((axis ? q.x : q.z) - g.u0) / Ground::kCell, b = ((axis ? q.z : q.y) - g.v0) / Ground::kCell;
        const int i = static_cast<int>(std::floor(a)), j = static_cast<int>(std::floor(b));
        fu = a - i; fv = b - j;
        return i < 0 || j < 0 || i + 1 >= g.w || j + 1 >= g.h ? -1 : j * g.w + i;
    };
    // from where it is to where it would be in the rest pose, by the bones of what it lies on
    Vec3 rest = p;
    XMMATRIX all = XMMatrixIdentity();
    float fu = 0, fv = 0;
    const ReinModel::Skin* had = nullptr;
    if (last >= 0) rest = through(p, XMLoadFloat4x4(&undo[r.skins[last].bones[0]]));   // where it was a moment ago is a good beginning
    for (int turn = 0; turn < 4; ++turn) {
        const int cell = cell_at(rest, fu, fv);
        if (cell < 0 && had) return 0;
        int near_by = cell < 0 ? -1 : g.skin[cell + (fu > .5f) + (fv > .5f ? g.w : 0)];
        if (near_by < 0 && !had) {                             // begin at whatever is nearest
            float best = 1e9f;
            for (int j = 0; j < g.h; j += 4) for (int i = 0; i < g.w; i += 4) {
                const int s = g.skin[j * g.w + i];
                if (s < 0) continue;
                const float a = g.u0 + i * Ground::kCell, b = g.v0 + j * Ground::kCell, h = g.height[j * g.w + i];
                const float far_off = length(through(axis ? Vec3{a, h, b} : Vec3{h * sign, b, a}, XMLoadFloat4x4(&bones[r.skins[s].bones[0]])) - p);
                if (far_off < best) best = far_off, near_by = s;
            }
        }
        if (near_by < 0) { last = -1; return 0; }
        last = near_by;
        const auto* skin = &r.skins[near_by];
        if (skin == had) break;
        had = skin;
        all = XMLoadFloat4x4(&bones[skin->bones[0]]) * skin->weights[0];
        for (int k = 1; k < 4 && skin->weights[k] > 0; ++k) all = all + XMLoadFloat4x4(&bones[skin->bones[k]]) * skin->weights[k];
        rest = through(p, XMMatrixInverse(nullptr, all));
    }
    const int cell = cell_at(rest, fu, fv);
    if (cell < 0) return 0;
    const float h00 = g.height[cell], h10 = g.height[cell + 1], h01 = g.height[cell + g.w], h11 = g.height[cell + g.w + 1];
    if (std::min({h00, h10, h01, h11}) < 0) return 0;
    const float over = axis ? rest.y : rest.x * sign;
    const float height = (h00 * (1 - fu) + h10 * fu) * (1 - fv) + (h01 * (1 - fu) + h11 * fu) * fv + kThick;
    if (over >= height || over < 0) return 0;
    const float du = std::clamp(((h10 - h00) * (1 - fv) + (h11 - h01) * fv) / Ground::kCell, -2.f, 2.f), dv = std::clamp(((h01 - h00) * (1 - fu) + (h11 - h10) * fu) / Ground::kCell, -2.f, 2.f);
    const Vec3 n = unit(axis ? Vec3{-du, 1, -dv} : Vec3{sign, -dv, -du});
    float deep = (height - over) * (axis ? n.y : n.x * sign);
    Vec3 out = n;
    if (hands) {
        const auto free = [&](int at, float y) { return at < 0 || at >= static_cast<int>(g.height.size()) || g.height[at] + kThick < y; };
        const Vec3 from = through(*hands, XMMatrixInverse(nullptr, all));
        float u, v;
        const int way = from.z < rest.z && free(cell_at(from, u, v), from.y) ? -1 : 1;
        for (int d = 1; d * Ground::kCell < std::max(deep, .16f); ++d) if (free(cell + d * way * g.w, over)) {
            deep = d * Ground::kCell;
            out = {0, 0, static_cast<float>(way)};
            break;
        }
    }
    plane.n = unit(turned_by(out, all));
    plane.d = dot(plane.n, p) + deep;
    plane.on = true;
    return deep;
}

}  // namespace

std::shared_ptr<const ReinModel> rein_of(FigureModel& figure, FigureMesh& mesh) {
    auto out = std::make_shared<ReinModel>();
    auto& r = *out;
    const auto place_of = [&](int node, Vec3& at) {            // in the rest pose, from what the skin was bound with
        for (const auto& b : figure.bones) if (b.node == node) {
            XMFLOAT4X4 m;
            XMStoreFloat4x4(&m, XMMatrixInverse(nullptr, XMLoadFloat4x4(&b.inverse_bind)));
            at = {m._41, m._42, m._43};
            return true;
        }
        return false;
    };
    std::vector<int> joint_of(figure.bones.size(), -1);        // side * 8 + number
    for (int s = 0; s < 2; ++s) {
        const std::string name = s ? "rein_r" : "rein_l";
        if ((r.end[s] = figure.node(name)) < 0) return nullptr;
        for (int i = 0; i < kJoints; ++i) {
            if ((r.bone[s][i] = figure.node(name + "_0" + std::to_string(i + 1))) < 0 || !place_of(r.bone[s][i], r.rest[s][i])) return nullptr;
            for (std::size_t b = 0; b < figure.bones.size(); ++b) if (figure.bones[b].node == r.bone[s][i]) joint_of[b] = s * 8 + i;
        }
    }
    r.head = figure.model.nodes[r.bone[0][0]].parent;
    if ((r.seat = figure.node("saddle")) < 0 || r.head < 0) return nullptr;

    auto& vertices = mesh.vertices;
    const auto on_rein = [&](const Corner& v) { int w = 0; for (int k = 0; k < 4; ++k) if (v.weights[k] && joint_of[v.bones[k]] >= 0) w += v.weights[k]; return w; };

    // the straps: one for each thing that may be worn
    std::vector<std::vector<const FigureMesh::Part*>> worn;
    for (const auto& p : mesh.parts) {
        auto it = std::find_if(worn.begin(), worn.end(), [&](const auto& w) { return w[0]->choice == p.choice && w[0]->label == p.label; });
        if (it == worn.end()) worn.push_back({&p}); else it->push_back(&p);
    }
    std::vector<char> hangs(vertices.size());                  // on the rein: it is no ground
    for (const auto& parts : worn) {
        std::unordered_map<std::uint32_t, std::uint32_t> number;
        std::vector<std::uint32_t> list;
        for (const auto* p : parts) for (unsigned i = p->first; i < p->first + p->count; ++i)
            if (number.try_emplace(mesh.indices[i], static_cast<std::uint32_t>(list.size())).second) list.push_back(mesh.indices[i]);
        if (std::none_of(list.begin(), list.end(), [&](std::uint32_t v) { return on_rein(vertices[v]) > 127; })) continue;
        Union pieces(list.size());
        std::unordered_map<std::uint64_t, std::uint32_t> places;
        for (std::uint32_t i = 0; i < list.size(); ++i) {
            const auto& p = vertices[list[i]].place;
            std::uint64_t key = 0;
            for (int k = 0; k < 3; ++k) key = key * 2097152 + static_cast<std::uint64_t>(std::llround(p[k] * 1e4) + 1048576);
            const auto [it, fresh] = places.try_emplace(key, i);
            if (!fresh) pieces.join(i, it->second);
        }
        for (const auto* p : parts) for (unsigned i = p->first; i + 2 < p->first + p->count; i += 3) {
            const auto a = number[mesh.indices[i]];
            pieces.join(a, number[mesh.indices[i + 1]]);
            pieces.join(a, number[mesh.indices[i + 2]]);
        }
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> loose;
        for (std::uint32_t i = 0; i < list.size(); ++i) loose[pieces.root(i)].push_back(list[i]);

        ReinModel::Strap strap;
        strap.choice = parts[0]->choice;
        strap.label = parts[0]->label;
        std::vector<std::uint32_t> on, line;                   // all that hangs on the rein, and the strap itself
        for (const auto& [root, part] : loose) {
            long sum = 0;
            unsigned joints = 0;
            for (const auto v : part) {
                sum += on_rein(vertices[v]);
                for (int k = 0; k < 4; ++k) if (vertices[v].weights[k] > 100 && joint_of[vertices[v].bones[k]] >= 0) joints |= 1u << joint_of[vertices[v].bones[k]];
            }
            if (!sum) continue;
            if (sum < 128l * static_cast<long>(part.size())) {   // it only lies beside the rein: a cloth would be drawn to the hands
                std::vector<std::uint32_t> away;
                for (const auto v : part) if (!on_rein(vertices[v])) away.push_back(v);
                for (const auto v : part) {
                    auto& a = vertices[v];
                    if (!on_rein(a) || away.empty()) continue;
                    const auto near_by = *std::min_element(away.begin(), away.end(), [&](auto x, auto y) { return length(of(vertices[x].place) - of(a.place)) < length(of(vertices[y].place) - of(a.place)); });
                    std::copy_n(vertices[near_by].bones, 4, a.bones);
                    std::copy_n(vertices[near_by].weights, 4, a.weights);
                }
                continue;
            }
            on.insert(on.end(), part.begin(), part.end());
            if (joints & (joints - 1)) line.insert(line.end(), part.begin(), part.end());
        }
        if (line.empty()) continue;

        // the line of the strap beyond the last joint, over the withers: from the side to the middle
        const float wide = std::abs(r.rest[0][4].x);
        constexpr int kLine = 16;
        Vec3 way[kLine + 1];
        int count[kLine + 1] = {};
        for (const auto v : line) {
            const Vec3 p = of(vertices[v].place);
            bool last = false;
            for (int k = 0; k < 4; ++k) last |= vertices[v].weights[k] > 60 && joint_of[vertices[v].bones[k]] >= 0 && joint_of[vertices[v].bones[k]] % 8 == 4;
            if (!last || std::abs(p.x) > wide) continue;
            const int i = static_cast<int>(std::lround((1 - std::abs(p.x) / wide) * kLine));
            way[i] += {std::abs(p.x), p.y, p.z};
            ++count[i];
        }
        way[0] = {wide, r.rest[0][4].y, r.rest[0][4].z};
        count[0] = 1;
        std::vector<Vec3> path;
        for (int i = 0; i <= kLine; ++i) if (count[i]) path.push_back(way[i] * (1.f / count[i]));
        if (path.size() < 3) continue;
        path.back().x = 0;
        std::vector<float> along(path.size());
        for (std::size_t i = 1; i < path.size(); ++i) along[i] = along[i - 1] + length(path[i] - path[i - 1]);
        const auto at_length = [&](float s) {
            std::size_t i = 1;
            while (i + 1 < path.size() && along[i] < s) ++i;
            return mix(path[i - 1], path[i], std::clamp((s - along[i - 1]) / std::max(along[i] - along[i - 1], 1e-6f), 0.f, 1.f));
        };
        float before = 0;
        for (int i = 1; i < kJoints; ++i) before += length(r.rest[0][i] - r.rest[0][i - 1]);
        const float most = along.back() - .05f;
        float grip = std::min(kReinLength - before, most);
        for (int k = 0; k < 8; ++k) grip = std::clamp(grip + kReinLength - before - length(at_length(grip) - r.rest[0][4]), .02f, most);   // so long in a straight line
        strap.grip[0] = strap.grip[1] = at_length(grip);
        strap.grip[1].x = -strap.grip[1].x;
        strap.middle = path.back();

        // what lies beyond the hands goes to bones of its own
        if (figure.bones.size() + 2 > 65535) return nullptr;
        unsigned ends[2];
        for (int s = 0; s < 2; ++s) {
            ends[s] = static_cast<unsigned>(figure.bones.size());
            FigureModel::Bone b{r.end[s], {}};
            XMStoreFloat4x4(&b.inverse_bind, XMMatrixTranslation(-strap.grip[s].x, -strap.grip[s].y, -strap.grip[s].z));
            figure.bones.push_back(b);
        }
        for (const auto v : on) {
            hangs[v] = 1;
            auto& a = vertices[v];
            const Vec3 p = of(a.place), q{std::abs(p.x), p.y, p.z};
            if (q.x >= wide) continue;
            float best = 1e9f, s = 0;
            for (std::size_t i = 1; i < path.size(); ++i) {
                const Vec3 d = path[i] - path[i - 1];
                const float t = std::clamp(dot(q - path[i - 1], d) / std::max(dot(d, d), 1e-9f), 0.f, 1.f), far_off = length(path[i - 1] + d * t - q);
                if (far_off < best) best = far_off, s = along[i - 1] + (along[i] - along[i - 1]) * t;
            }
            const float beyond = smooth((s - grip + .035f) / .07f), left = smooth((p.x + .07f) / .14f);
            if (beyond <= 0) continue;
            float had = 0;
            std::pair<float, unsigned> w[6];
            int n = 0;
            for (int k = 0; k < 4; ++k) {
                if (!a.weights[k]) continue;
                const bool rein = joint_of[a.bones[k]] >= 0;
                if (rein) had += a.weights[k];
                w[n++] = {a.weights[k] * (rein ? 1 - beyond : 1.f), a.bones[k]};
            }
            w[n++] = {had * beyond * left, ends[0]};
            w[n++] = {had * beyond * (1 - left), ends[1]};
            std::sort(w, w + n, [](const auto& x, const auto& y) { return x.first > y.first; });
            float sum = 0;
            for (int k = 0; k < std::min(n, 4); ++k) sum += w[k].first;
            int rest = 255;
            for (int k = 3; k >= 0; --k) {
                const int weight = !k ? rest : k < n ? static_cast<int>(std::lround(w[k].first / sum * 255)) : 0;
                a.weights[k] = static_cast<std::uint8_t>(weight);
                a.bones[k] = static_cast<std::uint16_t>(weight ? w[k].second : 0);
                rest -= weight;
            }
        }
        joint_of.resize(figure.bones.size(), -1);
        joint_of[ends[0]] = 5;
        joint_of[ends[1]] = 8 + 5;

        // the strap is bent already: how far it stands off the straight line from joint to joint
        for (int s = 0; s < 2; ++s) for (int i = 0; i <= kJoints; ++i) {
            const Vec3 a = i < kJoints ? r.rest[s][i] : strap.grip[s], b = i + 1 < kJoints ? r.rest[s][i + 1] : i + 1 == kJoints ? strap.grip[s] : strap.middle, d = b - a;
            Vec3 sum[kSamples];
            int n[kSamples] = {};
            for (const auto v : line) {
                bool mine = false;
                for (int k = 0; k < 4; ++k) mine |= vertices[v].weights[k] > 100 && joint_of[vertices[v].bones[k]] == s * 8 + i;
                if (!mine) continue;
                const Vec3 p = of(vertices[v].place);
                const float t = dot(p - a, d) / dot(d, d);
                const int k = static_cast<int>(std::floor(t * kSamples));
                if (k < 0 || k >= kSamples) continue;
                sum[k] += p - (a + d * t);
                ++n[k];
            }
            for (int k = 0; k < kSamples; ++k) if (n[k]) strap.off[s][i][k] = sum[k] * (1.f / n[k]);
        }
        r.straps.push_back(strap);
    }
    if (r.straps.empty()) return nullptr;

    // what it can lie on: the horse, and what it wears
    std::unordered_map<std::uint32_t, int> skins;
    for (const auto& parts : worn) {
        Gather side[2] = {{2, 1, 0, 1, -.2f, 1.4f, .85f, 2.35f}, {2, 1, 0, -1, -.2f, 1.4f, .85f, 2.35f}}, top(0, 2, 1, 1, -.3f, .3f, -.2f, 1.2f);
        const auto skin_of = [&](const Corner& v) {
            const auto [it, fresh] = skins.try_emplace(static_cast<std::uint32_t>(&v - vertices.data()), static_cast<int>(r.skins.size()));
            if (fresh) {
                ReinModel::Skin s;
                int order[4] = {0, 1, 2, 3};
                std::sort(order, order + 4, [&](int a, int b) { return v.weights[a] > v.weights[b]; });
                for (int k = 0; k < 4; ++k) s.bones[k] = v.bones[order[k]], s.weights[k] = v.weights[order[k]] / 255.f;
                r.skins.push_back(s);
            }
            return it->second;
        };
        for (const auto* p : parts) for (unsigned i = p->first; i + 2 < p->first + p->count; i += 3) {
            const Corner* t[3];
            bool skip = false;
            for (int k = 0; k < 3; ++k) t[k] = &vertices[mesh.indices[i + k]], skip |= hangs[mesh.indices[i + k]] != 0;
            if (skip) continue;
            for (auto& g : side) g.triangle(t, p->strands > 0, skin_of);
            top.triangle(t, p->strands > 0, skin_of);
        }
        for (const auto& s : r.skins) for (int k = 0; k < 4; ++k) if (s.weights[k] > 0) r.under.push_back(s.bones[k]);
        std::sort(r.under.begin(), r.under.end());
        r.under.erase(std::unique(r.under.begin(), r.under.end()), r.under.end());
        r.bodies.push_back({parts[0]->choice, parts[0]->label, {side[0].done(2), side[1].done(2)}, top.done()});
    }
    return out;
}

Rein::Hands Rein::hands_of(const Skeleton& skeleton, const Joints& places) {
    Hands out;
    out.ridden = true;
    for (int s = 0; s < 2; ++s) {
        const std::string side = s ? "_r" : "_l";
        const auto at = [&](const std::string& bone) { return places[skeleton.bone(bone + side)]; };
        for (const char* finger : {"index_0", "middle_0", "ring_0", "pinky_0"}) for (const char* joint : {"1", "2", "3"}) out.palm[s] += at(std::string(finger) + joint) * (1 / 12.f);
        out.leg[s] = {at("thigh"), at("calf"), at("foot")};
    }
    return out;
}

void Rein::step(Figure& horse, const Hands& hands, float dt) {
    const auto* rein = horse.model().rein.get();
    const auto wears = [&](const std::string& choice, const std::string& label) {
        if (choice.empty()) return true;
        const auto it = horse.worn.find(choice);
        return it != horse.worn.end() && it->second == label;
    };
    const ReinModel::Strap* strap = nullptr;
    if (rein) for (const auto& s : rein->straps) if (wears(s.choice, s.label)) { strap = &s; break; }
    if (!strap || !horse.placed()) { on_ = false; side_[0] = side_[1] = {}; return; }
    const auto& r = *rein;
    if (std::exchange(model_, rein) != rein || std::exchange(strap_, strap) != strap) on_ = false;
    if (!on_) for (auto& s : last_) for (auto& k : s) k.fill(-1);
    horse.again();

    // Everything from the root of the horse: there the ground it lies on stands nearly still.
    const Vec3 root = horse.at();
    const Quat look = horse.look(), un = back(look);
    const auto in = [&](const Vec3& p) { return un * (p - root); };
    const auto bone = [&](int node, Vec3& place, Quat& turn) { horse.bone(node, place, turn); place = in(place); turn = un * turn; };
    const XMMATRIX to_root = XMMatrixTranslation(-root.x, -root.y, -root.z) * XMMatrixRotationQuaternion(XMVectorSet(un.x, un.y, un.z, un.w));
    thread_local std::vector<XMFLOAT4X4> bones, undo;
    Vec3 seat, unused;
    Quat seat_turn, head;
    bone(r.head, unused, head);
    bone(r.seat, seat, seat_turn);

    // as the clip of the horse has it: how it lies when nobody holds it
    std::array<Vec3, 6> own[2];
    std::array<Quat, 6> own_turn[2];
    Vec3 own_middle;
    float link[2][kJoints], half[2];
    for (int s = 0; s < 2; ++s) {
        for (int i = 0; i < kJoints; ++i) {
            bone(r.bone[s][i], own[s][i], own_turn[s][i]);
            link[s][i] = length((i + 1 < kJoints ? r.rest[s][i + 1] : strap->grip[s]) - r.rest[s][i]);
        }
        own[s][5] = own[s][4] + own_turn[s][4] * (strap->grip[s] - r.rest[s][4]);
        own_turn[s][5] = own_turn[s][4];
        half[s] = length(strap->middle - strap->grip[s]);
        own_middle += (own[s][5] + own_turn[s][5] * (strap->middle - strap->grip[s])) * .5f;
    }
    if (!on_ || length(at_[0][0] - own[0][0]) > .5f) {
        for (int s = 0; s < 2; ++s) at_[s] = was_[s] = own[s], turned_[s] = own_turn[s], side_[s] = {}, loose_[s] = 9;
        middle_ = middle_was_ = own_middle;
        root_ = root;
        root_speed_ = {};
        on_ = true;
    }

    Vec3 palm[2];
    std::array<Vec3, 3> leg[2];
    for (int s = 0; s < 2 && dt > 0; ++s) {
        auto& side = side_[s];
        float all = 0;
        for (const float l : link[s]) all += l;
        palm[s] = in(hands.palm[s]);
        for (int k = 0; k < 3; ++k) leg[s][k] = in(hands.leg[s][k]);
        side.needed = hands.ridden ? length(palm[s] - own[s][0]) : 0;
        const Vec3 from_seat = back(seat_turn) * (palm[s] - seat);
        const bool there = hands.ridden && std::abs(from_seat.x) < .35f && from_seat.y > .05f && from_seat.z > 0;
        side.held = there && side.needed < all + (side.held ? .004f : -.01f);
        side.hold = side.held ? std::min(side.hold + dt / kTake, 1.f) : 0;
        loose_[s] = side.held ? 0 : loose_[s] + dt;
    }

    if (std::min(loose_[0], loose_[1]) > kFall + kSettle) {
        for (int s = 0; s < 2; ++s) at_[s] = was_[s] = own[s], turned_[s] = own_turn[s];
        middle_ = middle_was_ = own_middle;
    } else if (dt > 0) {
        const auto& all = horse.matrices();
        bones.resize(all.size());
        undo.resize(all.size());
        for (const int b : r.under) {
            const XMMATRIX m = matrix(all[b]) * to_root;
            XMStoreFloat4x4(&bones[b], m);
            XMStoreFloat4x4(&undo[b], XMMatrixInverse(nullptr, m));
        }
        const Vec3 speed = (root - root_) * (1 / dt);
        Vec3 push = (speed - root_speed_) * (-1 / dt);         // the horse gains speed, the rein stays behind
        if (const float l = length(push); l > 12) push = push * (12 / l);
        root_speed_ = speed;
        const Vec3 pull = un * (Vec3{0, -9.81f, 0} + push);
        const float h = dt / kSteps;
        const std::array<Vec3, 6> start[2] = {at_[0], at_[1]};
        std::vector<const ReinModel::Body*> grounds;
        for (const auto& b : r.bodies) if (grounds.size() < kGrounds && wears(b.choice, b.label)) grounds.push_back(&b);
        struct Touch { int s, link; float part; Vec3 off; Plane plane; };
        std::vector<Touch> touches;
        for (int step = 1; step <= kSteps; ++step) {
            const float t = static_cast<float>(step) / kSteps;
            const auto swing = [&](Vec3& now, Vec3& was) {     // was: a sub-step ago
                const Vec3 v = (now - was) * std::exp(-kDamp * h);
                was = now;
                now = now + v + pull * (h * h);
            };
            for (int s = 0; s < 2; ++s) {
                for (int i = 1; i < 6; ++i) swing(at_[s][i], was_[s][i]);
                at_[s][0] = mix(start[s][0], own[s][0], t);
                if (side_[s].held) at_[s][5] = mix(start[s][5], palm[s], t * std::min(1.f, dt / ((1 - side_[s].hold) * kTake + dt)));   // the hand has it, or it comes to the hand
            }
            swing(middle_, middle_was_);
            const auto point = [&](int s, int i) -> Vec3& { return i < 6 ? at_[s][i] : middle_; };
            const auto weight = [&](int s, int i) { return !i || (i == 5 && side_[s].held) ? 0.f : 1.f; };
            const Vec3 between_hands = (at_[0][5] + at_[1][5]) * .5f;
            // where it is in something: a plane for each piece of it
            if (step % 2) {                                    // twice a picture is enough
            touches.clear();
            for (int s = 0; s < 2; ++s) for (int i = 0; i <= kJoints; ++i) for (int k = i ? 0 : 1; k < kSamples; ++k) {   // beside the ring it lies on the cheek
                const float part = part_of(k);
                const Vec3 off = turned_[s][i] * strap->off[s][i][k], p = mix(point(s, i), point(s, i + 1), part) + off;
                for (std::size_t at = 0; at < grounds.size(); ++at) {
                    const auto* g = grounds[at];
                    Plane plane;                               // the loop lies on top, the rest slides down at its side
                    depth_in(r, i == kJoints ? g->top : g->side[s], i == kJoints, s ? -1.f : 1.f, p, bones, undo, last_[s][i * kSamples + k][at], plane, i == kJoints ? &between_hands : nullptr);
                    if (plane.on) touches.push_back({s, i, part, off, plane});
                }
                if (hands.ridden) for (const auto& l : leg) for (int j = 0; j < 2; ++j) {
                    const Vec3 d = l[j + 1] - l[j], c = l[j] + d * std::clamp(dot(p - l[j], d) / std::max(dot(d, d), 1e-6f), 0.f, 1.f), n = unit(p - c);
                    if (length(p - c) < kLeg) touches.push_back({s, i, part, off, {n, dot(n, c) + kLeg, true}});
                }
            }
            }
            const auto tie = [&](int s, int i, float want) {
                Vec3 &a = point(s, i), &b = point(s, i + 1);
                const float wa = weight(s, i), wb = weight(s, i + 1), l = length(b - a);
                if (l < 1e-6f || wa + wb <= 0) return;
                const Vec3 by = (b - a) * ((l - want) / l / (wa + wb));
                a = a + by * wa;
                b = b - by * wb;
            };
            for (int round = 0; round < kRounds; ++round) {
                for (int s = 0; s < 2; ++s) {
                    for (int i = 0; i < kJoints; ++i) tie(s, i, link[s][i]);
                    for (int i = kJoints - 1; i >= 0; --i) tie(s, i, link[s][i]);
                    tie(s, 5, half[s]);
                    for (int i = 0; i + 1 < kJoints; ++i) {
                        Vec3 &a = point(s, i), &b = point(s, i + 2);
                        const float least = (link[s][i] + link[s][i + 1]) * kBend, l = length(b - a), wa = weight(s, i), wb = weight(s, i + 2);
                        if (l >= least || l < 1e-6f || wa + wb <= 0) continue;
                        const Vec3 by = (b - a) * ((l - least) / l / (wa + wb) * .5f);
                        a = a + by * wa;
                        b = b - by * wb;
                    }
                }
                if (round + 1 == kRounds) break;               // the length has the last word
                for (const auto& c : touches) {
                    Vec3 &a = point(c.s, c.link), &b = point(c.s, c.link + 1);
                    const float wa = weight(c.s, c.link), wb = weight(c.s, c.link + 1), u = 1 - c.part, v = c.part;
                    const float miss = c.plane.d - dot(c.plane.n, a * u + b * v + c.off), w = wa * u * u + wb * v * v;
                    if (miss <= 0) continue;
                    const float by = std::min(miss, kPush) / std::max(w, .3f);
                    a += c.plane.n * (by * wa * u);
                    b += c.plane.n * (by * wb * v);
                }
            }
            for (int s = 0; s < 2; ++s) if (side_[s].held) {   // both ends to the point: from the hand to the ring and back
                const Vec3 hand = at_[s][5];
                auto& a = at_[s];
                for (int round = 0; round < 24; ++round) {
                    a[5] = hand;
                    for (int i = kJoints - 1; i > 0; --i) a[i] = a[i + 1] + unit(a[i] - a[i + 1]) * link[s][i];
                    for (int i = 0; i < kJoints; ++i) a[i + 1] = a[i] + unit(a[i + 1] - a[i]) * link[s][i];
                    if (length(a[5] - hand) < 3e-4f) break;
                }
            }
            const float rub = 1 - std::exp(-kRub * h);
            const auto was_of = [&](int s, int i) -> Vec3& { return i < 6 ? was_[s][i] : middle_was_; };
            for (const auto& c : touches) for (int i = c.link; i <= c.link + 1; ++i) was_of(c.s, i) = mix(was_of(c.s, i), point(c.s, i), rub * .5f);
            for (int s = 0; s < 2; ++s) for (int i = 1; i < 7; ++i) {   // a point that was pushed does not fly off
                const Vec3 v = point(s, i) - was_of(s, i);
                if (const float l = length(v); l > 6 * h) was_of(s, i) = point(s, i) - v * (6 * h / l);
            }
            for (int s = 0; s < 2; ++s) for (int i = 0; i <= kJoints; ++i) {
                const Vec3 rest = (i + 1 < kJoints ? r.rest[s][i + 1] : i + 1 == kJoints ? strap->grip[s] : strap->middle) - (i < kJoints ? r.rest[s][i] : strap->grip[s]);
                const Quat base = mix(head, seat_turn, i / 5.f);
                turned_[s][i] = unit(between(base * rest, point(s, i + 1) - at_[s][i]) * base);
            }
        }
    }
    root_ = root;

    for (int s = 0; s < 2; ++s) {
        const float over = side_[s].held ? 0 : smooth((loose_[s] - kFall) / kSettle);   // into the clip of the horse
        auto place = at_[s];
        auto turn = turned_[s];
        for (int i = 0; i < 6; ++i) place[i] = mix(place[i], own[s][i], over), turn[i] = mix(turn[i], own_turn[s][i], over);
        if (over < 1) for (int i = 0; i < kJoints; ++i) place[i + 1] = place[i] + unit(place[i + 1] - place[i]) * link[s][i];   // no bone longer than it is
        side_[s].short_by = side_[s].hold >= 1 && dt > 0 ? length(place[5] - palm[s]) : 0;
        for (int i = 0; i < 6; ++i) {
            shown_[s][i] = root + look * place[i];
            horse.lay(i < kJoints ? r.bone[s][i] : r.end[s], shown_[s][i], look * turn[i]);
        }
    }
}

}  // namespace catalog
