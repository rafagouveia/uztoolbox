#include "live.hpp"

#include "library.hpp"
#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <numeric>
#include <span>
#include <stdexcept>
#include <unordered_map>

using namespace DirectX;
using nlohmann::json;

namespace catalog {
namespace {

constexpr float kEdge = .009f;            // how long an edge may be, for every metre to it
constexpr const char* kKinds[] = {"model", "prop", "rock basalt", "rock stone", "crust", "melt", "standin", "ember", "ash", "fur"};   // as in stage.hlsl
constexpr unsigned kFur = 9;

float yaw_of(const XMFLOAT3& camera, const Actor& a) { return std::atan2(camera.y - a.y, camera.x - a.x) + XMConvertToRadians(a.turn) + XM_PIDIV2; }
XMFLOAT3 triple(const json& j) { return {j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()}; }

struct Whole { std::vector<SetVertex> v; std::vector<std::uint32_t> i; float area = 0; XMFLOAT3 lo{}, hi{}; };

Whole read_piece(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    char magic[8]{};
    std::uint32_t n[2]{};
    if (!in.read(magic, 8) || std::memcmp(magic, "UZPIECE1", 8) || !in.read(reinterpret_cast<char*>(n), 8)) throw std::runtime_error("this piece cannot be read: " + file.filename().string());
    Whole w;
    w.v.resize(n[0]);
    w.i.resize(n[1]);
    in.read(reinterpret_cast<char*>(w.v.data()), static_cast<std::streamsize>(w.v.size() * sizeof(SetVertex)));
    if (!in.read(reinterpret_cast<char*>(w.i.data()), static_cast<std::streamsize>(w.i.size() * 4))) throw std::runtime_error("this piece is cut off: " + file.filename().string());
    return w;
}

void measure(Whole& w) {
    w.lo = {1e9f, 1e9f, 1e9f};
    w.hi = {-1e9f, -1e9f, -1e9f};
    for (const auto& v : w.v) {
        w.lo = {std::min(w.lo.x, v.at[0]), std::min(w.lo.y, v.at[1]), std::min(w.lo.z, v.at[2])};
        w.hi = {std::max(w.hi.x, v.at[0]), std::max(w.hi.y, v.at[1]), std::max(w.hi.z, v.at[2])};
    }
    const float x = w.hi.x - w.lo.x, y = w.hi.y - w.lo.y, z = w.hi.z - w.lo.z;
    w.area = (x * y + y * z + x * z) * 2 * 1.3f;   // a rough stone
    for (const auto i : w.i) if (i >= w.v.size()) throw std::runtime_error("a piece of this set is broken");
}

// The mesh with about a quarter of its triangles, `level` times over; its corners keep all they have.
Whole fewer(const Whole& w, int level) {
    Whole out;
    std::vector<std::uint32_t> some(w.i.size());
    some.resize(meshopt_simplify(some.data(), w.i.data(), w.i.size(), w.v[0].at, w.v.size(), sizeof(SetVertex), std::max<std::size_t>(w.i.size() >> (2 * level), 180) / 3 * 3, 1.f, 0, nullptr));
    std::vector<std::uint32_t> to(w.v.size(), ~0u);
    out.i.reserve(some.size());
    for (const auto i : some) {   // only the corners that are left, in the order they are used
        if (to[i] == ~0u) { to[i] = static_cast<std::uint32_t>(out.v.size()); out.v.push_back(w.v[i]); }
        out.i.push_back(to[i]);
    }
    return out;
}

XMMATRIX matrix_of(const SetPart& p) {   // of row vectors, as DirectXMath has them
    const float* r = p.rows;
    return {r[0], r[4], r[8], 0, r[1], r[5], r[9], 0, r[2], r[6], r[10], 0, r[3], r[7], r[11], 1};
}
void XM_CALLCONV put(SetPart& p, FXMMATRIX m) {
    XMFLOAT4X4 f;
    XMStoreFloat4x4(&f, m);
    for (int row = 0; row < 3; ++row) for (int k = 0; k < 4; ++k) p.rows[row * 4 + k] = f.m[k][row];
}

std::uint32_t XM_CALLCONV packed(FXMVECTOR n, bool flesh) {
    XMFLOAT3 f;
    XMStoreFloat3(&f, XMVectorClamp(n, XMVectorReplicate(-1), XMVectorReplicate(1)));
    const auto ten = [](float x) { return static_cast<std::uint32_t>(std::lround((x * .5f + .5f) * 1023)); };
    return ten(f.x) | ten(f.y) << 10 | ten(f.z) << 20 | (flesh ? 1u << 31 : 0u);
}

constexpr float kDeep[3] = {1, .32f, .2f};                   // how far each colour gets in the flesh, the red farthest
constexpr float kFar = 6;                                    // light farther than this many times `reach` is not counted
// Red comes out of the shade much farther from the light than one profile says. Fitted on the light of a path tracer, on two poses of one creature:
constexpr float kWide = 5, kWidely = 1 / 3.f;                // a second profile, so many times as wide, has this share of the red
constexpr float kCell = 3.3f;                                // one corner stands for all in a cube of so many times `reach`; the same for every corner, so nothing is grainy

// Which corners of a creature give their light to which, through the flesh: Burley's profile over the straight way between them, so that it also goes
// through a thin leg. `reach`: of the red, in metres of the creature. Where more corners are near than are counted, every so-manieth from the nearest out.
std::vector<Soak> soaks_of(std::span<const SetVertex> v, const std::vector<float>& area, float reach) {
    const float far = reach * kFar;
    const auto cell = [&](const float (&at)[3], int k) { return static_cast<int>(std::floor(at[k] / far)); };
    const auto key = [](int x, int y, int z) { return (static_cast<std::uint64_t>(x & 0x1fffff) << 42) | (static_cast<std::uint64_t>(y & 0x1fffff) << 21) | static_cast<std::uint64_t>(z & 0x1fffff); };
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> cells;
    for (std::uint32_t i = 0; i < v.size(); ++i) cells[key(cell(v[i].at, 0), cell(v[i].at, 1), cell(v[i].at, 2))].push_back(i);
    std::vector<Soak> out(v.size() * kSoaks, Soak{});
    struct Stand { double at[3]{}, area = 0; float best = 1e30f; std::uint32_t corner = 0; };
    std::map<std::uint64_t, Stand> cubes;                    // in order, so that two runs give the same table
    const auto cube = [&](std::uint32_t i) { const auto n = [&](int k) { return static_cast<int>(std::floor(v[i].at[k] / (reach * kCell))); }; return key(n(0), n(1), n(2)); };
    for (std::uint32_t i = 0; i < v.size(); ++i) {
        auto& c = cubes[cube(i)];
        const double a = std::max(area[i], 1e-12f);
        c.area += a;
        for (int k = 0; k < 3; ++k) c.at[k] += a * v[i].at[k];
    }
    for (std::uint32_t i = 0; i < v.size(); ++i) {
        auto& c = cubes[cube(i)];
        float d = 0;
        for (int k = 0; k < 3; ++k) { const float x = v[i].at[k] - static_cast<float>(c.at[k] / c.area); d += x * x; }
        if (d < c.best) { c.best = d; c.corner = i; }
    }
    std::vector<Stand> stands;
    for (const auto& [k, c] : cubes) stands.push_back(c);
    const auto some = [&](std::uint32_t first, std::uint32_t last) {
        std::vector<std::pair<float, std::uint32_t>> near_, wide;
        for (std::uint32_t i = first; i < last; ++i) {
            near_.clear();
            for (int n = 0; n < 27; ++n) {
                const auto in = cells.find(key(cell(v[i].at, 0) + n % 3 - 1, cell(v[i].at, 1) + n / 3 % 3 - 1, cell(v[i].at, 2) + n / 9 - 1));
                if (in == cells.end()) continue;
                for (const auto j : in->second) {
                    const float x = v[j].at[0] - v[i].at[0], y = v[j].at[1] - v[i].at[1], z = v[j].at[2] - v[i].at[2], d = std::sqrt(x * x + y * y + z * z);
                    if (d < far) near_.push_back({d, j});
                }
            }
            std::sort(near_.begin(), near_.end());
            const std::size_t count = std::min<std::size_t>(near_.size(), kSoaks - kWideSoaks);
            float all[3]{};
            for (std::size_t k = 0; k < count; ++k) {
                const auto [d, j] = near_[k * near_.size() / count];
                auto& o = out[i * std::size_t{kSoaks} + k];
                o.from = j;
                const float round = std::sqrt(std::max(area[j], 1e-12f) / XM_PI);     // of the disc a corner stands for
                for (int c = 0; c < 3; ++c) {
                    const float s = reach * kDeep[c];
                    o.much[c] = d < round ? 1 - std::exp(-round / s) / 4 - std::exp(-round / (3 * s)) * 3 / 4 : (std::exp(-d / s) + std::exp(-d / (3 * s))) / (8 * XM_PI * s * d) * area[j];
                    all[c] += o.much[c];
                }
            }
            for (std::size_t k = 0; k < count; ++k) for (int c = 0; c < 3; ++c) out[i * std::size_t{kSoaks} + k].much[c] *= (c ? 1 : 1 - kWidely) / std::max(all[c], 1e-30f);
            wide.clear();
            for (std::uint32_t k = 0; k < stands.size(); ++k) {
                const auto& at = v[stands[k].corner].at;
                wide.push_back({std::hypot(at[0] - v[i].at[0], at[1] - v[i].at[1], at[2] - v[i].at[2]), k});
            }
            const std::size_t some_ = std::min<std::size_t>(wide.size(), kWideSoaks);
            std::partial_sort(wide.begin(), wide.begin() + std::min(some_ + 1, wide.size()), wide.end());
            const float edge = some_ < wide.size() ? wide[some_].first : 1e30f, s = reach * kWide;
            float red = 0;
            for (std::size_t k = 0; k < some_; ++k) {
                const auto [d, j] = wide[k];
                auto& o = out[i * std::size_t{kSoaks} + kSoaks - kWideSoaks + k];
                o.from = stands[j].corner;
                // 0 for the first that is not counted, so that nothing jumps where another one takes its place
                o.much[0] = (std::exp(-d / s) + std::exp(-d / (3 * s))) / std::max(d, reach) * static_cast<float>(stands[j].area) * std::max(1 - d * d / (edge * edge), 1e-6f);
                red += o.much[0];
            }
            for (std::size_t k = 0; k < some_; ++k) out[i * std::size_t{kSoaks} + kSoaks - kWideSoaks + k].much[0] *= kWidely / red;
        }
    };
    std::vector<std::future<void>> parts;
    const auto size = static_cast<std::uint32_t>(v.size()), step = size / 8 + 1;
    for (std::uint32_t i = 0; i < size; i += step) parts.push_back(std::async(std::launch::async, some, i, std::min(i + step, size)));
    for (auto& p : parts) p.get();
    return out;
}

}  // namespace

float Live::ground_at(float x, float y) const {
    if (line_.empty()) return 0;
    const auto at = [&](float v) { return std::min<std::size_t>(std::lower_bound(line_.begin(), line_.end(), v) - line_.begin(), line_.size() - 1); };
    return height_[at(y) * line_.size() + at(x)];
}

std::shared_ptr<Live> Live::read(const json& j, const std::vector<std::uint8_t>& bytes, const std::filesystem::path& root, const std::filesystem::path& glb) {
    auto live = std::make_shared<Live>();
    auto& s = *live;
    const auto block = [&](const std::string& name) {
        const auto& b = j.at("blocks").at(name);
        const std::size_t at = b.at(0), size = b.at(1);
        if (at + size > bytes.size()) throw std::runtime_error("this set is cut off");
        return std::pair(bytes.data() + at, size);
    };
    const auto numbers = [&](const std::string& name, auto one) {
        const auto [from, size] = block(name);
        std::vector<decltype(one)> out(size / sizeof one);
        std::memcpy(out.data(), from, out.size() * sizeof one);
        return out;
    };
    s.plan = j.at("plan");
    s.line_ = j.at("line").get<std::vector<float>>();
    s.height_ = numbers("height", 0.f);
    if (s.height_.size() != s.line_.size() * s.line_.size()) throw std::runtime_error("this set has no ground");
    s.floor_ = j.at("floor");
    s.reach = j.at("reach"); s.haze = j.at("haze"); s.lift = j.at("lift"); s.pitch = j.at("pitch");
    s.sky = triple(j.at("sky"));
    if (j.contains("daylight")) {
        const auto& d = j.at("daylight");
        const auto& sun = d.at("sun");   // turn, up, size, light, colour: as a lamp of the rig, without its distance
        const float light = sun.at(3);
        const auto hue = triple(sun.at(4));
        s.day = Daylight{triple(d.at("zenith")), triple(d.at("horizon")), triple(d.at("ground")), {hue.x * light, hue.y * light, hue.z * light}, triple(d.at("returns")), sun.at(0), sun.at(1), sun.at(2)};
    }
    s.mood = j.at("mood").get<std::map<std::string, float>>();
    s.props = j.at("props").get<std::vector<std::string>>();
    s.camera = triple(j.at("camera").at("at"));
    s.target = triple(j.at("camera").at("target"));
    for (const auto& p : j.at("pieces")) {
        SetPiece o{p.at("name"), p.at("group"), p.at("what"), p.at("own")};
        o.x = o.x0 = p.at("at").at(0); o.y = o.y0 = p.at("at").at(1); o.turn = o.turn0 = p.at("turn"); o.scale = o.scale0 = p.at("scale");
        o.candles = o.candles0 = p.value("candles", 0.f); o.base = p.value("base", 0.f); o.free = p.value("free", false);
        s.pieces.push_back(o);
    }
    for (const auto& p : j.value("left", nlohmann::json::array())) s.left_out.push_back({p.at("name"), p.at("group"), p.at("what")});
    for (const auto& c : j.at("creatures")) s.actors.push_back({c.at("clip"), c.at("frame"), c.at("at").at(0), c.at("at").at(1), c.at("turn"), c.value("scale", 1.f), c.value("glow", 1.f), c.value("model", 0), c.value("wear", Worn{})});
    for (std::size_t i = 0; i < s.actors.size(); ++i) {
        const auto& c = j.at("creatures").at(i);
        auto& a = s.actors[i];
        if (!c.contains("stands")) continue;
        for (const auto& row : c.at("stands")) for (const float x : row) a.stands.push_back(x);
        if (a.stands.size() != 12) throw std::runtime_error("the place of a creature on a piece is not 3 rows of 4 numbers");
        a.x0 = a.x; a.y0 = a.y; a.yaw0 = yaw_of(s.camera, a);
    }
    for (const auto& [name, l] : j.at("lights").items()) {
        const auto c = triple(l.at(5));
        s.rig.push_back({name, l.at(0), l.at(1), l.at(2), l.at(3), l.at(4), c, l.size() > 6 ? l.at(6).get<float>() : 70.f});
    }
    for (const auto& l : j.at("footlights")) s.footlights.push_back({l.at(0), l.at(1), l.at(2), l.at(3), triple(l.at(4)), static_cast<int>(s.footlights.size())});
    for (const auto& l : j.at("lamps")) {
        const std::string kind = l.at("kind");
        if (kind == "lights" || kind == "footlights") continue;   // these are counted from the camera, here
        Lamp o{l.at("name"), kind, l.at("piece").is_null() ? -1 : l.at("piece").get<int>()};
        o.at = triple(l.at("at")); o.to = triple(l.at("to")); o.colour = triple(l.at("colour"));
        o.size = l.at("size"); o.power = l.at("power"); o.spread = l.at("spread"); o.haze = l.at("haze");
        s.fixed.push_back(o);
    }

    // the meshes, whole; then each with as many triangles as its places ask for
    const auto& rows = j.at("meshes");
    std::vector<std::future<Whole>> reading;
    for (const auto& m : rows)
        reading.push_back(std::async(std::launch::async, [&, m] {
            Whole w;
            if (m.contains("file")) w = read_piece(root / wide(m.at("file")));
            else {
                const auto [v, vs] = block(m.at("vertices"));
                const auto [i, is] = block(m.at("indices"));
                w.v.resize(vs / sizeof(SetVertex)); std::memcpy(w.v.data(), v, vs);
                w.i.resize(is / 4); std::memcpy(w.i.data(), i, is);
            }
            measure(w);
            return w;
        }));
    std::vector<Whole> whole;
    for (auto& r : reading) whole.push_back(r.get());
    s.laid_ = numbers("parts", SetPart{});
    const auto of = numbers("of", std::array<std::int32_t, 2>{});
    if (of.size() != s.laid_.size()) throw std::runtime_error("this set is broken");
    std::map<std::pair<int, int>, std::vector<std::uint32_t>> same;   // mesh and level: its parts
    for (std::uint32_t k = 0; k < of.size(); ++k) {
        const auto& p = s.laid_[k];
        const auto& w = whole.at(of[k][0]);
        const std::string kind = rows[of[k][0]].at("kind");
        const XMMATRIX m = matrix_of(p);
        const float scale = XMVectorGetX(XMVector3Length(m.r[0]));
        int level = 0;
        if (kind.starts_with("rock") || kind == "standin") {
            const XMVECTOR half = XMVectorScale(XMLoadFloat3(&w.hi) - XMLoadFloat3(&w.lo), .5f), middle = XMVector3Transform(XMLoadFloat3(&w.lo) + half, m);
            const float wide_ = XMVectorGetX(XMVector3Length(half)) * scale * .7f;
            const auto away = [&](const XMFLOAT3& from) { return XMVectorGetX(XMVector3Length(middle - XMLoadFloat3(&from))) - wide_; };
            const float edge = kEdge * std::pow(std::max(std::min(away(s.camera), away(s.target)), .7f), 1.3f), want = 2 * w.area * scale * scale / (edge * edge);
            level = std::clamp(static_cast<int>(std::lround(std::log(std::max(1.f, w.i.size() / 3 / std::max(want, 60.f))) / std::log(4.f))), 0, 5);
        }
        same[{of[k][0], level}].push_back(k);
        s.of_piece.push_back(of[k][1]);
    }
    std::vector<std::future<Whole>> reducing;
    for (const auto& [key, list] : same) reducing.push_back(std::async(std::launch::async, [&, key] { return key.second ? fewer(whole[key.first], key.second) : whole[key.first]; }));
    s.parts = s.laid_;
    s.placed_of_.resize(s.parts.size());
    std::size_t at = 0;
    std::uint32_t light = 0;
    const auto kind_of = [](const std::string& name) { return static_cast<unsigned>(std::find(std::begin(kKinds), std::end(kKinds), name) - std::begin(kKinds)); };
    const auto place = [&](std::uint32_t part, std::uint32_t corners) {
        s.placed_of_[part].push_back(static_cast<std::uint32_t>(s.placed.size()));
        s.batch_of_.push_back(static_cast<std::uint32_t>(s.batches.size() - 1));
        s.placed.push_back({part, light});
        light += corners;
    };
    for (const auto& [key, list] : same) {
        const auto w = reducing[at++].get();
        const auto& m = rows[key.first];
        Batch b;
        b.kind = kind_of(m.at("kind"));
        b.shell = m.value("shell", false);
        int n = 0;
        for (const auto& t : m.at("maps")) if (n < 4) b.maps[n++] = t;
        b.range = {static_cast<std::uint32_t>(s.indices.size()), static_cast<std::uint32_t>(w.i.size()), static_cast<std::uint32_t>(s.vertices.size()), static_cast<std::uint32_t>(w.v.size())};
        b.first = static_cast<std::uint32_t>(s.placed.size());
        b.count = static_cast<std::uint32_t>(list.size());
        s.vertices.insert(s.vertices.end(), w.v.begin(), w.v.end());
        s.indices.insert(s.indices.end(), w.i.begin(), w.i.end());
        s.batches.push_back(b);
        for (const auto k : list) place(k, b.range.points);
    }

    // the models: the triangles of each once, its corners for every one that stands there
    const json models = j.contains("models") ? j.at("models") : json::array({j.at("model")});
    std::vector<std::future<Model>> loading;
    for (const auto& m : models) loading.push_back(std::async(std::launch::async, [file = m.contains("glb") ? root / wide(m.at("glb")) : glb] { return load_glb(file, {}, false); }));
    for (const auto& a : s.actors) if (a.model < 0 || a.model >= static_cast<int>(models.size())) throw std::runtime_error("this set names a model it does not have");
    s.bare_.resize(s.actors.size());
    for (auto& l : loading) {
        const int which = static_cast<int>(s.bodies_.size());
        auto& b = s.bodies_.emplace_back();
        b.model = l.get();
        std::vector<char> worn(b.model.draws.size(), 0);   // by one of them at least
        for (std::size_t a = 0; a < s.actors.size(); ++a) {
            if (s.actors[a].model != which) continue;
            s.bare_[a] = unworn_of(b.model, s.actors[a].wear);
            for (std::size_t d = 0; d < worn.size(); ++d) if (s.wears(static_cast<int>(a), static_cast<int>(d))) worn[d] = 1;
        }
        for (std::size_t d = 0; d < b.model.draws.size(); ++d) {
            const auto& from = b.model.draws[d];
            if (b.model.materials[from.material].blended || !worn[d]) continue;   // it has no way of drawing it: a shade would be a solid shell
            Skinned o{static_cast<int>(d), 0, static_cast<std::uint32_t>(s.indices.size())};
            for (std::uint32_t k = 0; k < from.index_count; ++k) { const auto i = b.model.indices[from.first_index + k]; s.indices.push_back(i); o.corners = std::max(o.corners, i + 1); }
            b.skinned.push_back(o);
            b.corners += o.corners;
        }
    }
    for (std::size_t a = 0; a < s.actors.size(); ++a) {
        const int which = s.actors[a].model;
        const auto& body = s.bodies_[which];
        const auto& skins = models.at(which);
        const auto part = static_cast<std::uint32_t>(s.parts.size());
        s.body_.push_back(static_cast<std::uint32_t>(s.vertices.size()));
        s.body_part_.push_back(part);
        s.parts.push_back({{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, 1, 1, 0, skins.at("skin_from")});
        s.of_piece.push_back(-2 - static_cast<int>(a));
        s.placed_of_.emplace_back();
        std::uint32_t base = s.body_.back();
        std::uint32_t corners = 0;
        for (const auto& d : body.skinned) if (s.wears(static_cast<int>(a), d.draw)) corners += d.corners;
        s.vertices.resize(s.vertices.size() + corners);
        const auto strands = skins.value("strands", json::object());   // hair by object: how rough it is; its third map tells of strands, not of a surface
        for (const auto& d : body.skinned) {
            if (!s.wears(static_cast<int>(a), d.draw)) continue;
            const auto& from = body.model.draws[d.draw];
            const auto& material = body.model.materials[from.material];
            const auto& tools = skins.at("tools");
            const auto& name = body.model.objects[from.object].name;
            const auto part_of = name + "/" + material.name;   // an object of two materials has maps for each
            Batch b;
            b.kind = strands.contains(name) ? kStrand : material.name == "Hair" ? kFur : 0;
            if (b.kind == kStrand) b.even = strands.at(name);
            int n = 0;
            for (const auto& t : tools.contains(part_of) ? tools.at(part_of) : tools.contains(name) ? tools.at(name) : skins.at("maps")) if (n < 4) b.maps[n++] = t;
            if (b.maps[0] >= 0) b.cutoff = material.cutoff;
            b.range = {d.first_index, from.index_count, base, d.corners};
            b.first = static_cast<std::uint32_t>(s.placed.size());
            b.count = 1;
            s.batches.push_back(b);
            place(part, b.range.points);
            base += d.corners;
        }
    }
    s.points.resize(light);
    for (std::size_t a = 0; a < s.actors.size(); ++a) s.place_actor(static_cast<int>(a));
    for (std::uint32_t k = 0; k < s.placed.size(); ++k) if (s.of_piece[s.placed[k].part] >= -1) s.put_points(k);
    std::map<std::tuple<int, std::string, float, std::vector<char>>, std::uint32_t> soaked;   // those that stand alike have the same
    for (std::size_t a = 0; a < s.actors.size(); ++a) {
        const auto& who = s.actors[a];
        const auto& skins = models.at(who.model);
        const float much = skins.value("flesh", 0.f), inside = skins.value("inside", 0.f);
        const auto& own = s.placed_of_[s.body_part_[a]];
        if (much <= 0 || inside <= 0 || own.empty()) continue;
        const std::uint32_t base = s.body_[a], count = static_cast<std::uint32_t>((a + 1 < s.body_.size() ? s.body_[a + 1] : s.vertices.size()) - base);
        const auto [at, fresh] = soaked.try_emplace({who.model, who.clip, who.frame, s.bare_[a]}, static_cast<std::uint32_t>(s.soaks.size()));
        if (fresh) {
            const std::span<const SetVertex> v(s.vertices.data() + base, count);
            std::vector<float> area(count);
            for (const auto p : own) {
                const auto& r = s.batches[s.batch_of_[p]].range;
                for (std::uint32_t k = 0; k < r.count; k += 3) {
                    std::uint32_t c[3];
                    XMVECTOR q[3];
                    for (int n = 0; n < 3; ++n) {
                        c[n] = s.indices[r.first + k + n] + r.base - base;
                        q[n] = XMVectorSet(v[c[n]].at[0], v[c[n]].at[1], v[c[n]].at[2], 0);
                    }
                    const float third = XMVectorGetX(XMVector3Length(XMVector3Cross(q[1] - q[0], q[2] - q[0]))) / 6;
                    for (const auto n : c) area[n] += third;
                }
            }
            const auto more = soaks_of(v, area, inside);
            s.soaks.insert(s.soaks.end(), more.begin(), more.end());
        }
        s.flesh.push_back({s.placed[own.front()].light, count, at->second, much});
    }
    s.clean();
    return live;
}

std::vector<XMFLOAT4> Live::balls() const {
    std::vector<XMFLOAT4> of(batches.size()), out(placed.size());
    for (std::size_t n = 0; n < batches.size(); ++n) {
        const auto& r = batches[n].range;
        XMVECTOR lo = XMVectorReplicate(1e30f), hi = -lo;
        const auto at = [&](std::uint32_t k) { const auto& v = vertices[r.base + k]; return XMVectorSet(v.at[0], v.at[1], v.at[2], 0); };
        for (std::uint32_t k = 0; k < r.points; ++k) { lo = XMVectorMin(lo, at(k)); hi = XMVectorMax(hi, at(k)); }
        const XMVECTOR middle = (lo + hi) / 2;
        float wide = 0;
        for (std::uint32_t k = 0; k < r.points; ++k) wide = std::max(wide, XMVectorGetX(XMVector3LengthSq(at(k) - middle)));
        XMStoreFloat4(&of[n], XMVectorSetW(middle, std::sqrt(wide)));
    }
    for (std::size_t k = 0; k < placed.size(); ++k) {
        const auto& b = of[batch_of_[k]];
        const XMMATRIX m = matrix_of(parts[placed[k].part]);
        const float scale = std::sqrt(XMVectorGetX(XMVector3LengthSq(m.r[0])) + XMVectorGetX(XMVector3LengthSq(m.r[1])) + XMVectorGetX(XMVector3LengthSq(m.r[2])));   // never too small
        XMStoreFloat4(&out[k], XMVectorSetW(XMVector3Transform(XMVectorSet(b.x, b.y, b.z, 1), m), b.w * scale));
    }
    return out;
}

void Live::put_points(std::uint32_t which) {
    const auto& p = placed[which];
    const auto& b = batches[batch_of_[which]];
    const XMMATRIX m = matrix_of(parts[p.part]);
    for (std::uint32_t k = 0; k < b.range.points; ++k) {
        const auto& v = vertices[b.range.base + k];
        auto& o = points[p.light + k];
        XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(o.at), XMVector3Transform(XMVectorSet(v.at[0], v.at[1], v.at[2], 1), m));
        o.normal = packed(XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(v.normal[0], v.normal[1], v.normal[2], 0), m)), b.kind == 0 || b.kind == kFur || b.kind == kStrand);
    }
    new_points.push_back({p.light, b.range.points});
}

float Live::height_of(const SetPiece& p) const { return p.base + p.up + (p.free ? 0 : ground_at(p.x, p.y) - ground_at(p.x0, p.y0)); }

void Live::place_piece(int piece) {
    const auto& p = pieces.at(piece);
    const float k = p.gone ? 0 : p.scale / std::max(p.scale0, 1e-4f);
    const XMMATRIX move = XMMatrixTranslation(-p.x0, -p.y0, -p.base) * XMMatrixScaling(k, k, k) * XMMatrixRotationZ(XMConvertToRadians(p.turn - p.turn0)) * XMMatrixTranslation(p.x, p.y, height_of(p));
    for (std::size_t i = 0; i < laid_.size(); ++i) {
        if (of_piece[i] != piece) continue;
        put(parts[i], matrix_of(laid_[i]) * move);
        for (const auto w : placed_of_[i]) put_points(w);
    }
}

XMFLOAT3 Live::sun_way() const {
    const float a = std::atan2(camera.y - target.y, camera.x - target.x) + XMConvertToRadians(day->turn), up = XMConvertToRadians(day->up);
    return {std::cos(a) * std::cos(up), std::sin(a) * std::cos(up), std::sin(up)};
}

void Live::place_actor(int actor) {
    const auto& a = actors.at(actor);
    const auto& [model_, skinned_, all] = bodies_.at(a.model);
    const auto found = std::find_if(model_.clips.begin(), model_.clips.end(), [&](const Clip& c) { return c.name == a.clip; });
    const int clip = found == model_.clips.end() ? -1 : static_cast<int>(found - model_.clips.begin());
    std::vector<XMFLOAT4X4> world;
    std::vector<XMFLOAT3X4> bones;
    pose_nodes(model_, clip, clip < 0 ? 0 : std::min(a.frame / 30, model_.clips[clip].duration), world);
    palette(model_, world, bones);
    std::vector<XMMATRIX> ready(bones.size());
    const XMMATRIX upright{1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};      // +Y up to +Z up
    for (std::size_t i = 0; i < bones.size(); ++i) ready[i] = XMLoadFloat3x4(&bones[i]) * upright;
    const float yaw = yaw_of(camera, a), c = std::cos(yaw), n = std::sin(yaw);
    std::vector<float> under;
    std::uint32_t to = body_[actor];
    for (const auto& s : skinned_) {
        if (!wears(actor, s.draw)) continue;
        const auto& d = model_.draws[s.draw];
        for (std::uint32_t k = 0; k < s.corners; ++k, ++to) {
            const auto& v = model_.vertices[d.base_vertex + k];
            XMMATRIX m{};
            if (d.skin < 0) m = ready[d.bone_base];
            else for (int w = 0; w < 4; ++w) if (v.weights[w]) m += ready[d.bone_base + v.joints[w]] * (v.weights[w] / 65535.f);
            XMFLOAT3 at, normal;
            XMStoreFloat3(&at, XMVector3Transform(XMLoadFloat3(&v.position), m));
            XMStoreFloat3(&normal, XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&v.normal), m)));
            auto& o = vertices[to];
            o = {{at.x, at.y, at.z}, {static_cast<std::int16_t>(normal.x * 32767), static_cast<std::int16_t>(normal.y * 32767), static_cast<std::int16_t>(normal.z * 32767), 0}, {}, {}, {}, {}};
            const auto whole = [](float x) { return static_cast<std::uint16_t>(std::lround((x - std::floor(x)) * 65535)); };
            o.uv[0] = whole(v.uv.x);
            o.uv[1] = whole(1 - v.uv.y);
            if (at.z < .012f && a.stands.empty()) under.push_back(ground_at(a.x + (at.x * c - at.y * n) * a.scale, a.y + (at.x * n + at.y * c) * a.scale));
        }
    }
    new_vertices.push_back({body_[actor], to - body_[actor]});
    float z = lift;
    if (!under.empty()) {   // on slabs the upper ones carry, on crust the claws press in
        std::sort(under.begin(), under.end());
        z += floor_ ? under[under.size() * 3 / 4] : std::accumulate(under.begin(), under.end(), 0.f) / under.size();
    }
    auto& part = parts[body_part_[actor]];
    part.glow = a.glow;
    if (const auto& t = a.stands; !t.empty())
        put(part, XMMatrixScaling(a.scale, a.scale, a.scale) * XMMATRIX(t[0], t[4], t[8], 0, t[1], t[5], t[9], 0, t[2], t[6], t[10], 0, 0, 0, 0, 1) * XMMatrixRotationZ(yaw - a.yaw0) *
            XMMatrixTranslation(t[3] + a.x - a.x0, t[7] + a.y - a.y0, t[11]));
    else put(part, XMMatrixScaling(a.scale, a.scale, a.scale) * XMMatrixRotationX(XMConvertToRadians(pitch)) * XMMatrixRotationZ(yaw) * XMMatrixTranslation(a.x, a.y, z));
    for (const auto w : placed_of_[body_part_[actor]]) put_points(w);
}

std::vector<Lamp> Live::lamps() const {
    std::vector<Lamp> out;
    for (auto l : fixed) {
        if (l.piece >= 0) {
            const auto& p = pieces[l.piece];
            if (p.gone) continue;
            const float k = p.scale / std::max(p.scale0, 1e-4f), a = XMConvertToRadians(p.turn - p.turn0), x = (l.at.x - p.x0) * k, y = (l.at.y - p.y0) * k;
            l.at = {p.x + x * std::cos(a) - y * std::sin(a), p.y + x * std::sin(a) + y * std::cos(a), (l.at.z - p.base) * k + height_of(p)};
            if (l.kind == "candles") l.power = p.candles;
        }
        if (l.power > 0) out.push_back(l);
    }
    const float base = std::atan2(camera.y - target.y, camera.x - target.x);
    for (const auto& r : rig) {   // as Stage.light of stage.py
        const auto left = mood.find(r.name);
        const float a = base + XMConvertToRadians(r.turn), e = XMConvertToRadians(r.up), far_ = r.far_ * reach;
        Lamp l{r.name, "lights"};
        l.at = {target.x + std::cos(a) * std::cos(e) * far_, target.y + std::sin(a) * std::cos(e) * far_, target.z + std::sin(e) * far_};
        l.to = target;
        l.size = r.size * reach;
        l.power = r.power * reach * reach * .22f * (left == mood.end() ? 1 : left->second);
        l.colour = r.colour;
        l.spread = r.spread;
        l.haze = haze;
        if (l.power > 0) out.push_back(l);
    }
    for (const auto& f : footlights) {   // as Stage.footlights
        const float a = base + XMConvertToRadians(f.turn), x = target.x + std::cos(a) * f.far_, y = target.y + std::sin(a) * f.far_;
        Lamp l{"Footlight", "footlights"};
        l.at = {x, y, ground_at(x, y) + f.size * .6f};
        l.to = target;
        l.size = f.size;
        l.power = f.power;
        l.colour = f.colour;
        l.spread = 95;
        if (l.power > 0) out.push_back(l);
    }
    return out;
}

}  // namespace catalog
