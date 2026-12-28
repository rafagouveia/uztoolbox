#include "hang.hpp"

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_set>

namespace catalog {
using namespace DirectX;

namespace {
constexpr int kSteps = 2;
constexpr float kJump = .5f;                 // metres in one picture: it was put somewhere else
constexpr float kStill = .5f;                // seconds without motion: it sleeps
constexpr float kWakes = .003f;              // metres that its pivot has to go for that

float smooth(float t) { t = std::clamp(t, 0.f, 1.f); return t * t * (3 - 2 * t); }
Vec3 of(const float* v) { return {v[0], v[1], v[2]}; }
Vec3 through(const Vec3& p, FXMMATRIX m) { XMFLOAT3 o; XMStoreFloat3(&o, XMVector3Transform(XMVectorSet(p.x, p.y, p.z, 1), m)); return {o.x, o.y, o.z}; }
XMMATRIX carried(const std::vector<Matrix34>& all, const HangModel::Swing& s) {   // from the rest pose into the world
    XMMATRIX out = XMMatrixScaling(0, 0, 0);
    out.r[3] = XMVectorZero();
    for (const auto& [bone, weight] : s.at) {
        XMFLOAT4X4 m;
        XMStoreFloat4x4(&m, XMMatrixIdentity());
        const auto* v = reinterpret_cast<const float*>(&all[bone]);
        for (int row = 0; row < 3; ++row) for (int k = 0; k < 4; ++k) m.m[k][row] = v[row * 4 + k];
        out = out + XMLoadFloat4x4(&m) * weight;
    }
    return out;
}
Quat turn_of(FXMMATRIX m) {
    XMVECTOR s, r, t;
    Quat out{0, 0, 0, 1};
    if (!XMMatrixDecompose(&s, &r, &t, m)) return out;
    XMFLOAT4 q;
    XMStoreFloat4(&q, r);
    return {q.x, q.y, q.z, q.w};
}

// The tongues that are sewn along a rein: small loose pieces, weighted to the strap, that stand away from it.
void tongues(FigureModel& figure, FigureMesh& mesh, const std::vector<std::vector<std::uint32_t>>& pieces, HangModel::Set& set) {
    std::unordered_set<int> strap_bones;
    for (int b = 0; b < static_cast<int>(figure.bones.size()); ++b) if (figure.model.nodes[figure.bones[b].node].name.starts_with("rein_")) strap_bones.insert(b);
    std::vector<const std::vector<std::uint32_t>*> small;
    std::vector<Vec3> strap;
    std::unordered_set<std::uint32_t> strap_vertices;
    for (const auto& piece : pieces) {
        float on = 0;
        Vec3 low{9, 9, 9}, high{-9, -9, -9};
        for (const auto i : piece) {
            const auto& v = mesh.vertices[i];
            for (int k = 0; k < 4; ++k) if (strap_bones.contains(v.bones[k])) on += v.weights[k] / 255.f;
            low = {std::min(low.x, v.place[0]), std::min(low.y, v.place[1]), std::min(low.z, v.place[2])};
            high = {std::max(high.x, v.place[0]), std::max(high.y, v.place[1]), std::max(high.z, v.place[2])};
        }
        if (on < piece.size() * .4f) continue;
        const Vec3 size = high - low;
        if (std::max({size.x, size.y, size.z}) > .16f) strap_vertices.insert(piece.begin(), piece.end());
        else if (length(size) > .05f && piece.size() < 80) small.push_back(&piece);
    }
    if (small.empty() || strap_vertices.empty()) return;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {   // the strap as a cloud of points, so close that the nearest is good enough
        const auto *a = &mesh.indices[i];
        if (!strap_vertices.contains(a[0]) || !strap_vertices.contains(a[1]) || !strap_vertices.contains(a[2])) continue;
        const Vec3 p = of(mesh.vertices[a[0]].place), q = of(mesh.vertices[a[1]].place), r = of(mesh.vertices[a[2]].place);
        const int n = std::clamp(static_cast<int>(std::max({length(q - p), length(r - p), length(r - q)}) / .006f), 1, 24);
        for (int u = 0; u <= n; ++u) for (int v = 0; u + v <= n; ++v) strap.push_back(p + (q - p) * (float(u) / n) + (r - p) * (float(v) / n));
    }
    for (const auto* piece : small) {
        std::vector<std::pair<float, std::uint32_t>> far_off;
        for (const auto i : *piece) {
            const Vec3 p = of(mesh.vertices[i].place);
            float best = 9;
            for (const auto& s : strap) if (std::abs(s.x - p.x) < best && std::abs(s.y - p.y) < best) best = std::min(best, length(s - p));
            far_off.push_back({best, i});
        }
        std::sort(far_off.begin(), far_off.end());
        const float most = far_off.back().first, least = far_off.front().first;
        if (most < .035f) continue;                              // a buckle
        HangModel::Swing swing;
        std::map<int, float> held;
        int sewn = 0, ends = 0;
        for (const auto& [d, i] : far_off) {
            const auto& v = mesh.vertices[i];
            if (d < least + (most - least) * .15f) {
                swing.pivot += of(v.place);
                ++sewn;
                for (int k = 0; k < 4; ++k) if (v.weights[k]) held[v.bones[k]] += v.weights[k] / 255.f;
            }
            if (d > least + (most - least) * .75f) swing.tip += of(v.place), ++ends;
        }
        swing.pivot = swing.pivot * (1.f / sewn);
        swing.tip = swing.tip * (1.f / ends);
        int parent = 0;
        float heaviest = 0;
        for (const auto& [bone, weight] : held) {
            swing.at.push_back({bone, weight / sewn});
            if (weight > heaviest) heaviest = weight, parent = bone;
        }
        swing.damp = 8;
        swing.drag = .045f;
        swing.flutter = .5f;
        swing.side = std::abs(swing.pivot.x) < .06f ? -1 : swing.pivot.x > 0 ? 0 : 1;
        const unsigned bone = add_bone(figure, "hang_tongue_" + std::to_string(set.swings.size() + 1), static_cast<unsigned>(parent), swing.pivot);
        swing.node = figure.bones[bone].node;
        for (const auto& [d, i] : far_off) {                     // sewn on at its root, free from a centimetre on
            auto& v = mesh.vertices[i];
            const float free = smooth((d - least - .002f) / .012f);
            std::vector<std::pair<float, unsigned>> weights{{free, bone}};
            for (int k = 0; k < 4; ++k) if (v.weights[k]) weights.push_back({v.weights[k] / 255.f * (1 - free), v.bones[k]});
            weigh(v, weights);
        }
        set.swings.push_back(std::move(swing));
    }
}
}  // namespace

std::shared_ptr<const HangModel> hang_of(FigureModel& figure, FigureMesh& mesh) {
    if (!figure.rein) return nullptr;
    auto out = std::make_shared<HangModel>();
    for (const auto& parts : worn_parts(mesh)) {
        if (parts[0]->choice.empty()) continue;
        HangModel::Set set{parts[0]->choice, parts[0]->label, {}};
        tongues(figure, mesh, loose_pieces(mesh, parts), set);
        if (!set.swings.empty()) out->sets.push_back(std::move(set));
    }
    return out->sets.empty() ? nullptr : out;
}

void Hang::step(Figure& horse, Rein& rein, float dt) {
    const auto* model = horse.model().hang.get();
    awake_ = 0;
    if (!model) return;
    if (std::exchange(model_, model) != model) {
        states_.clear();
        for (const auto& s : model->sets) states_.emplace_back(s.swings.size());
    }
    time_ += dt;
    for (std::size_t k = 0; k < model->sets.size(); ++k) {
        const auto& set = model->sets[k];
        const auto worn = horse.worn.find(set.choice);
        if (!horse.placed() || worn == horse.worn.end() || worn->second != set.label) {
            for (auto& s : states_[k]) s.on = false;
            continue;
        }
        struct Laid { int node; Vec3 place; Quat turn; };
        std::vector<Laid> laid;
        const auto& all = horse.matrices();
        for (std::size_t i = 0; i < set.swings.size(); ++i) {
            const auto& w = set.swings[i];
            auto& s = states_[k][i];
            const XMMATRIX m = carried(all, w);
            const Vec3 pivot = through(w.pivot, m), stiff = through(w.tip, m);
            const float reach = length(w.tip - w.pivot);
            if (!s.on || length(pivot - s.pivot) > kJump) {
                const Vec3 down = pivot + Vec3{0, -reach, 0};
                s = {pivot, down, down, pivot, 0, {}, true};
                s.last.fill(-1);
            }
            const Vec3 before = s.pivot;
            const bool sleeps = s.still > kStill && length(pivot - s.slept) < kWakes;
            if (sleeps) { s.tip += pivot - before; s.was = s.tip; }
            else if (dt > 0) {
                ++awake_;
                const float h = dt / kSteps;
                const Vec3 start = s.tip, ride = (pivot - before) * (1 / dt);   // its joint is stiff: it goes with what it hangs on
                for (int step = 1; step <= kSteps; ++step) {
                    const Vec3 hung = mix(before, pivot, float(step) / kSteps);
                    Vec3 v = (s.tip - s.was) * (1 / h);
                    const float fast = std::min(length(v), 14.f);
                    Vec3 pull{0, -9.81f, 0};
                    if (w.flutter > 0 && fast > .5f) {         // the air leaves it now on this side, now on that one
                        const float at = static_cast<float>(std::fmod(time_ + (step - kSteps) * h, 1000.0)), own = i * 2.399f;
                        const Vec3 aside = cross(unit(v), unit(s.tip - hung)), up = unit(s.tip - hung);
                        pull += aside * (w.flutter * w.drag * fast * fast * (std::sin(at * (19 + fast) + own) + .6f * std::sin(at * (31 + 1.7f * fast) + own * 2.1f)));
                        pull += cross(up, aside) * (w.flutter * w.drag * fast * fast * .7f * std::sin(at * (24 + fast) + own * 1.3f));
                    }
                    v = (ride + (v - ride) * std::exp(-w.damp * h)) * (1 / (1 + w.drag * fast * h)) + pull * h;
                    s.was = s.tip;
                    s.tip += v * h;
                    s.tip = hung + unit(s.tip - hung) * reach;
                    if (w.side >= 0 && step == kSteps) {       // it lies on the horse, not in it
                        Vec3 out;
                        for (const float part : {1.f, .55f}) {
                            const float deep = rein.deep(horse, w.side, mix(hung, s.tip, part), s.last, out);
                            if (deep <= 0) continue;
                            const Vec3 by = out * std::min(deep / part, .06f);
                            s.tip = hung + unit(s.tip + by - hung) * reach;
                            s.was = mix(s.was + by, s.tip - (pivot - before) * (1.f / kSteps), .1f);
                        }
                    }
                }
                const Vec3 along = (s.tip - start) - (pivot - before);
                s.still = length(along) < 2e-4f && length(pivot - before) < 2e-4f ? s.still + dt : 0;
                s.slept = pivot;
            }
            s.pivot = pivot;
            const Quat turn = turn_of(m);
            laid.push_back({w.node, pivot, unit(between(stiff - pivot, s.tip - pivot) * turn)});
        }
        for (const auto& l : laid) horse.lay(l.node, l.place, l.turn);
    }
}

}  // namespace catalog
