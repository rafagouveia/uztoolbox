#include "hang.hpp"

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_set>
#include <utility>

namespace catalog {
using namespace DirectX;

namespace {
constexpr int kSteps = 2;
constexpr float kJump = .5f;                 // metres in one picture: it was put somewhere else
constexpr float kStill = .5f;                // seconds in one place: it sleeps
constexpr float kRests = .001f;              // metres round it that count as one place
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
using Piece = std::vector<std::uint32_t>;

struct Box { Vec3 low{9, 9, 9}, high{-9, -9, -9}; };
Box box_of(const FigureMesh& mesh, const Piece& piece) {
    Box b;
    for (const auto i : piece) {
        const auto* p = mesh.vertices[i].place;
        b.low = {std::min(b.low.x, p[0]), std::min(b.low.y, p[1]), std::min(b.low.z, p[2])};
        b.high = {std::max(b.high.x, p[0]), std::max(b.high.y, p[1]), std::max(b.high.z, p[2])};
    }
    return b;
}
const std::string& name_of(const FigureModel& figure, int bone) { return figure.model.nodes[figure.bones[bone].node].name; }
float on_bones(const FigureModel& figure, const FigureMesh& mesh, const Piece& piece, std::string_view name) {   // the part of its weight that is on bones of that name
    float on = 0;
    for (const auto i : piece) for (int k = 0; k < 4; ++k)
        if (const auto& v = mesh.vertices[i]; v.weights[k] && name_of(figure, v.bones[k]).find(name) != std::string::npos) on += v.weights[k] / 255.f;
    return on / piece.size();
}
Vec3 end_of(const FigureMesh& mesh, Piece piece, float part, bool low) {   // the middle of its lowest or its highest points
    std::sort(piece.begin(), piece.end(), [&](auto a, auto b) { return (mesh.vertices[a].place[1] < mesh.vertices[b].place[1]) == low && mesh.vertices[a].place[1] != mesh.vertices[b].place[1]; });
    piece.resize(std::max<std::size_t>(1, static_cast<std::size_t>(piece.size() * part)));
    Vec3 sum;
    for (const auto i : piece) sum += of(mesh.vertices[i].place);
    return sum * (1.f / piece.size());
}
unsigned hung_on(const FigureMesh& mesh, const Piece& piece, HangModel::Swing& swing) {   // where most of it is weighted to
    std::map<int, float> held;
    for (const auto i : piece) for (int k = 0; k < 4; ++k) if (const auto& v = mesh.vertices[i]; v.weights[k]) held[v.bones[k]] += v.weights[k] / 255.f / piece.size();
    unsigned parent = 0;
    float heaviest = 0;
    for (const auto& [bone, weight] : held) {
        swing.at.push_back({bone, weight});
        if (weight > heaviest) heaviest = weight, parent = bone;
    }
    return parent;
}
Vec3 outwards(const Vec3& p) { return unit(Vec3{p.x, 0, p.z - std::clamp(p.z, -.6f, .5f)}); }   // from the axis of the trunk
Vec3 rest_of(const FigureModel::Bone& b, Quat& turn) {
    const XMMATRIX m = XMMatrixInverse(nullptr, XMLoadFloat4x4(&b.inverse_bind));
    turn = turn_of(m);
    return through({}, m);
}
int bone_on(const FigureModel& figure, int node) {
    for (std::size_t b = 0; b < figure.bones.size(); ++b) if (figure.bones[b].node == node) return static_cast<int>(b);
    return -1;
}

// Stirrups on their leathers and what a traveller hangs on his saddle: they have bones, which the clips leave stiff on the saddle.
void loads(const FigureModel& figure, const FigureMesh& mesh, const std::vector<Piece>& pieces, HangModel::Set& set) {
    std::map<int, Piece> of_node;
    for (const auto& piece : pieces) for (const auto i : piece) for (int k = 0; k < 4; ++k)
        if (const auto& v = mesh.vertices[i]; v.weights[k] > 127) of_node[figure.bones[v.bones[k]].node].push_back(i);
    const auto hang = [&](int node, const Piece& piece, int on, float damp, float drag, float limit) {
        const int bone = bone_on(figure, node), parent = bone_on(figure, figure.model.nodes[node].parent);
        if (bone < 0 || (on < 0 && parent < 0)) return -1;
        HangModel::Swing swing;
        swing.node = node;
        swing.pivot = rest_of(figure.bones[bone], swing.rest);
        swing.tip = end_of(mesh, piece, .1f, true);
        swing.on = on;
        if (on < 0) swing.at = {{parent, 1.f}};
        swing.out = {swing.pivot.x > 0 ? 1.f : -1.f, 0, 0};
        swing.damp = damp;
        swing.drag = drag;
        swing.limit = limit;
        set.swings.push_back(std::move(swing));
        return static_cast<int>(set.swings.size()) - 1;
    };
    for (const auto& [node, piece] : of_node) {
        const std::string& name = figure.model.nodes[node].name;
        if (name.find("Traveller_tack_hang_") != std::string::npos) hang(node, piece, -1, 3, .03f, .55f);
        const auto at = name.find("tack_stirrup_leather_");
        if (at == std::string::npos) continue;
        std::string iron = name;
        iron.erase(at + 13, 8);                                  // tack_stirrup_l
        const auto below = of_node.find(figure.node(iron));
        const int foot = name.back() == 'l' ? 0 : 1, leather = hang(node, piece, -1, 1.8f, .02f, .9f);
        if (leather < 0) continue;
        set.swings[leather].foot = foot;
        if (below == of_node.end()) continue;
        if (const int i = hang(below->first, below->second, leather, 2.2f, .01f, 1.1f); i >= 0) {
            set.swings[i].foot = foot;
            set.swings[leather].tip = set.swings[i].pivot;
        }
    }
}

// The Tournament's dress: the tassels on the edge of its cloth, the drops of the bead row and the bow on the tail. The cloth itself is as the clips have it.
void dress(FigureModel& figure, FigureMesh& mesh, const std::vector<Piece>& pieces, HangModel::Set& set) {
    std::vector<Piece> tassels;
    for (const auto& piece : pieces) {
        if (on_bones(figure, mesh, piece, "rein_") > .3f || on_bones(figure, mesh, piece, "stirrup") > .3f || on_bones(figure, mesh, piece, "hang_") > .3f) continue;
        const Box b = box_of(mesh, piece);
        const Vec3 size = b.high - b.low;
        if (on_bones(figure, mesh, piece, "tail_") > .6f) {
            if (piece.size() < 300 || size.y < .25f) continue;   // the knot
            HangModel::Swing bow;
            bow.tip = bow.pivot = end_of(mesh, piece, .12f, true);
            const unsigned parent = hung_on(mesh, piece, bow);
            bow.out = {0, 0, -1};
            bow.spring = 9, bow.damp = 6, bow.drag = .12f, bow.flutter = .8f, bow.limit = .16f;
            const unsigned bone = add_bone(figure, "hang_bow_" + std::to_string(set.swings.size() + 1), parent, bow.tip);
            bow.node = figure.bones[bone].node;
            for (const auto i : piece) {
                auto& v = mesh.vertices[i];
                const float u = (b.high.y - v.place[1]) / size.y, free = u * (.4f + .6f * u);
                std::vector<std::pair<float, unsigned>> w{{free, bone}};
                for (int k = 0; k < 4; ++k) if (v.weights[k]) w.push_back({v.weights[k] / 255.f * (1 - free), v.bones[k]});
                weigh(v, w);
            }
            set.swings.push_back(std::move(bow));
        } else if (piece.size() >= 40 && piece.size() <= 50 && b.low.y > 1.15f && b.high.y < 1.42f && size.y > .03f && size.y < .12f && b.low.z > .3f) {
            HangModel::Swing drop;
            drop.pivot = end_of(mesh, piece, .15f, false);
            drop.tip = end_of(mesh, piece, .25f, true);
            const unsigned parent = hung_on(mesh, piece, drop);
            drop.out = outwards(drop.pivot);
            drop.damp = 5, drop.drag = .03f, drop.limit = .9f;
            const unsigned bone = add_bone(figure, "hang_drop_" + std::to_string(set.swings.size() + 1), parent, drop.pivot);
            drop.node = figure.bones[bone].node;
            for (const auto i : piece) weigh(mesh.vertices[i], {{1.f, bone}});
            set.swings.push_back(std::move(drop));
        } else if (piece.size() <= 50 && b.high.y < .9f && std::max({size.x, size.y, size.z}) < .12f) {
            const auto one = std::find_if(tassels.begin(), tassels.end(), [&](const Piece& t) {   // the knot and the threads are one
                const Box o = box_of(mesh, t);
                return std::hypot(o.low.x + o.high.x - b.low.x - b.high.x, o.low.z + o.high.z - b.low.z - b.high.z) < .06f;
            });
            if (one == tassels.end()) tassels.push_back(piece);
            else one->insert(one->end(), piece.begin(), piece.end());
        }
    }
    for (const auto& piece : tassels) {
        HangModel::Swing tassel;
        tassel.pivot = end_of(mesh, piece, .06f, false);
        tassel.tip = end_of(mesh, piece, .25f, true);
        const unsigned parent = hung_on(mesh, piece, tassel);
        tassel.out = outwards(tassel.pivot);
        tassel.damp = 4, tassel.drag = .05f, tassel.flutter = .3f, tassel.limit = 1.1f;
        const unsigned bone = add_bone(figure, "hang_tassel_" + std::to_string(set.swings.size() + 1), parent, tassel.pivot);
        tassel.node = figure.bones[bone].node;
        for (const auto i : piece) weigh(mesh.vertices[i], {{1.f, bone}});
        set.swings.push_back(std::move(tassel));
    }
}
}  // namespace

std::shared_ptr<const HangModel> hang_of(FigureModel& figure, FigureMesh& mesh) {
    if (!figure.rein) return nullptr;
    auto out = std::make_shared<HangModel>();
    if (const int b = bone_on(figure, figure.node("saddle")); b >= 0) out->back = figure.bones[b].node, rest_of(figure.bones[b], out->back_rest);
    for (const auto& parts : worn_parts(mesh)) {
        if (parts[0]->choice.empty()) continue;
        HangModel::Set set{parts[0]->choice, parts[0]->label, {}};
        const auto pieces = loose_pieces(mesh, parts);
        tongues(figure, mesh, pieces, set);
        if (out->back >= 0) loads(figure, mesh, pieces, set);
        if (out->back >= 0 && set.label == "Tournament") dress(figure, mesh, pieces, set);
        if (!set.swings.empty()) out->sets.push_back(std::move(set));
    }
    return out->sets.empty() ? nullptr : out;
}

void Hang::step(Figure& horse, Rein& rein, const Rein::Hands& rider, float dt) {
    const auto* model = horse.model().hang.get();
    awake_ = 0;
    if (!model) return;
    if (std::exchange(model_, model) != model) {
        states_.clear();
        for (const auto& s : model->sets) states_.emplace_back(s.swings.size());
    }
    time_ += dt;
    if (!horse.placed()) {
        for (auto& set : states_) for (auto& s : set) s.on = false;
        return;
    }
    if (!rein.on()) horse.again();                               // the clip, and not what was laid in the last picture
    const auto worn = [&](const HangModel::Set& set) { const auto it = horse.worn.find(set.choice); return it != horse.worn.end() && it->second == set.label; };
    const auto in_clip = [&](const HangModel::Swing& w, Vec3& pivot, Quat& turn) { horse.bone(w.node, pivot, turn); turn = turn * back(w.rest); };
    Quat trunk = horse.look();
    if (model->back >= 0) { Vec3 p; horse.bone(model->back, p, trunk); trunk = trunk * back(model->back_rest); }
    const float lies = 1 - smooth(((trunk * Vec3{0, 1, 0}).y - .35f) / .3f);   // thrown on its side: as the clip has it
    bool near[2] = {};
    if (rider.ridden) for (const auto& set : model->sets) if (worn(set)) for (const auto& w : set.swings) if (w.foot >= 0 && w.on >= 0) {
        Vec3 p;
        Quat q;
        in_clip(w, p, q);
        near[w.foot] |= length(p + q * (w.tip - w.pivot) - rider.leg[w.foot][2]) < (foot_[w.foot] ? .32f : .24f);
    }
    for (int f = 0; f < 2; ++f) foot_[f] = near[f], in_[f] = std::clamp(in_[f] + (near[f] ? dt : -dt) / .2f, 0.f, 1.f);

    const auto air = [&](const Vec3& v, const Vec3& a, const Vec3& b, const HangModel::Swing& w, std::size_t i, float at) {   // it leaves on this side, now on that one
        const float fast = std::min(length(v), 14.f), own = i * 2.399f, push = w.flutter * w.drag * fast * fast;
        return a * (push * (std::sin(at * (19 + fast) + own) + .6f * std::sin(at * (31 + 1.7f * fast) + own * 2.1f))) + b * (push * .7f * std::sin(at * (24 + fast) + own * 1.3f));
    };
    struct Laid { int node; Vec3 place; Quat turn; };
    std::vector<Laid> laid;
    std::vector<std::pair<Vec3, Quat>> stands;                   // of each swing of a set: its pivot, and the turn from the rest pose
    for (std::size_t k = 0; k < model->sets.size(); ++k) {
        const auto& set = model->sets[k];
        if (!worn(set)) {
            for (auto& s : states_[k]) s.on = false;
            continue;
        }
        const auto& all = horse.matrices();
        stands.assign(set.swings.size(), {});
        for (std::size_t i = 0; i < set.swings.size(); ++i) {
            const auto& w = set.swings[i];
            auto& s = states_[k][i];
            Vec3 pivot;
            Quat base;
            if (w.on >= 0) {
                base = stands[w.on].second;
                pivot = stands[w.on].first + base * (w.pivot - set.swings[w.on].pivot);
            } else {
                const XMMATRIX m = carried(all, w);
                pivot = through(w.pivot, m);
                base = turn_of(m);
            }
            const float h = dt / kSteps, now = static_cast<float>(std::fmod(time_, 1000.0));
            const Vec3 out = trunk * w.out;
            const Vec3 stiff = base * (w.tip - w.pivot);
            const float reach = length(w.tip - w.pivot), bound = dot(w.out, w.tip - w.pivot);
            const bool guarded = dot(w.out, w.out) > .5f;
            if (!s.on || length(pivot - s.pivot) > kJump) {
                const Vec3 first = w.spring > 0 ? pivot : guarded ? pivot + stiff : pivot + Vec3{0, -reach, 0};
                s = {pivot, first, first, pivot, first, first - pivot, 0, {}, true};
                s.last.fill(-1);
            }
            const Vec3 before = s.pivot, ride = dt > 0 ? (pivot - before) * (1 / dt) : Vec3{};   // it goes with what it hangs on
            const bool sleeps = s.still > kStill && length(pivot - s.slept) < kWakes;
            if (sleeps) { s.tip += pivot - before; s.was = s.tip; }
            else if (dt > 0) {
                ++awake_;
                for (int step = 1; step <= kSteps; ++step) {
                    const Vec3 hung = mix(before, pivot, float(step) / kSteps);
                    Vec3 v = (s.tip - s.was) * (1 / h);
                    const float fast = std::min(length(v), 14.f), at = now + (step - kSteps) * h;
                    Vec3 pull = w.spring > 0 ? (hung - s.tip) * (w.spring * w.spring) : Vec3{0, -9.81f, 0};
                    if (w.flutter > 0 && fast > .5f) {
                        const Vec3 along = w.spring > 0 ? unit(cross(out, v)) : unit(s.tip - hung), aside = w.spring > 0 ? out : cross(unit(v), along);
                        pull += air(v, aside, w.spring > 0 ? along : cross(along, aside), w, i, at);
                    }
                    v = (ride + (v - ride) * std::exp(-w.damp * h)) * (1 / (1 + w.drag * fast * h)) + pull * h;
                    s.was = s.tip;
                    s.tip += v * h;
                    if (w.spring > 0) {
                        Vec3 off = s.tip - hung;
                        if (const float in = dot(off, out); in < -.02f) off = off - out * (in + .02f), s.was = s.was - out * (in + .02f);
                        if (const float l = length(off); l > 2 * w.limit) { const Vec3 less = off * (2 * w.limit / l - 1); off += less; s.was += less; }
                        s.tip = hung + off;
                        continue;
                    }
                    s.tip = hung + unit(s.tip - hung) * reach;
                    if (w.limit > 0) if (const Vec3 off = s.tip - hung; -off.y < reach * std::cos(w.limit)) {   // what is strapped down, or heavy, does not fly up
                        const Vec3 level{off.x, 0, off.z}, to = hung + (length(level) > 1e-5f ? unit(level) * std::sin(w.limit) : Vec3{}) * reach + Vec3{0, -std::cos(w.limit), 0} * reach;
                        s.was += to - s.tip;
                        s.tip = to;
                    }
                    if (guarded) if (const float in = dot(s.tip - hung, out) - bound; in < 0) {   // against the horse, as far as it lay in the rest pose
                        const Vec3 to = hung + unit(s.tip - hung - out * in) * reach;
                        s.was += to - s.tip;
                        s.tip = to;
                    }
                    if (w.side >= 0 && step == kSteps) {       // it lies on the horse, not in it
                        Vec3 away;
                        for (const float part : {1.f, .55f}) {
                            const float deep = rein.deep(horse, w.side, mix(hung, s.tip, part), s.last, away);
                            if (deep <= 0) continue;
                            const Vec3 by = away * std::min(deep / part, .06f);
                            s.tip = hung + unit(s.tip + by - hung) * reach;
                            s.was = mix(s.was + by, s.tip - (pivot - before) * (1.f / kSteps), .1f);
                        }
                    }
                }
                const Vec3 lean = s.tip - pivot;                        // not its speed: between two folds of the horse it can go to and fro by a hair without an end
                if (length(lean - s.rests) < kRests && length(pivot - s.slept) < kRests) s.still += dt;
                else s.still = 0, s.rests = lean, s.slept = pivot;
            }
            s.pivot = pivot;
            if (w.spring > 0) {                                  // the cloth gives less the farther it is
                const Vec3 off = s.tip - pivot;
                const float far_off = length(off) / w.limit;
                laid.push_back({w.node, pivot + off * ((1 - lies) / std::sqrt(1 + far_off * far_off)), base});
                continue;
            }
            Quat turn = unit(between(stiff, s.tip - pivot) * base);
            if (const float hold = guarded ? std::max(w.foot >= 0 ? in_[w.foot] : 0, lies) : 0; hold > 0) {
                Vec3 at;
                Quat as;
                if (w.at.size() > 1) at = pivot, as = base;       // sewn to cloth
                else in_clip(w, at, as);
                const float eased = smooth(hold);
                turn = mix(turn, as, eased);
                pivot = mix(pivot, at, eased);
                if (hold >= 1) {                                 // from there it goes on when it is let go
                    const Vec3 tip = pivot + turn * (w.tip - w.pivot);
                    s.was = tip - (tip - s.held) * (1.f / kSteps);
                    if (length(tip - s.held) > .3f) s.was = tip;
                    s.held = s.tip = tip;
                    s.pivot = pivot;
                }
            }
            stands[i] = {pivot, turn};
            laid.push_back({w.node, pivot, unit(turn * w.rest)});
        }
    }
    for (const auto& l : laid) horse.lay(l.node, l.place, l.turn);
}

}  // namespace catalog
