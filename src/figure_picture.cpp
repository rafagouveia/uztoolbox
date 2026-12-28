#include "uzasset/figure_picture.hpp"

#include "uzasset/cook_preview.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace uzasset {
namespace {

using D3 = fbx::Double3;
using F3 = std::array<float, 3>;

D3 operator-(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
D3 operator+(const D3& a, const D3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
D3 operator*(const D3& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
D3 unit(const D3& a) {
    const double n = std::sqrt(dot(a, a));
    return n > 1e-20 ? a * (1 / n) : D3{0, 0, 1};
}
double linear(double c) { return c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4); }
double screen(double c) { return c <= .0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - .055; }

// One map with its smaller copies; a place outside runs on by repeating.
struct Map {
    struct Level {
        std::uint32_t w{}, h{};
        std::vector<std::uint8_t> rgba;
    };
    std::vector<Level> levels;

    explicit Map(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        const auto text = path.generic_u8string();
        const std::string name(reinterpret_cast<const char*>(text.data()), text.size());
        if (!in) throw std::runtime_error("Cannot read the map " + name);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        PreviewRgba8Image image;
        try {
            image = decode_preview_png_rgba8(bytes.data(), bytes.size(), 16384);
        } catch (const std::exception& e) {
            throw std::runtime_error("The map " + name + ": " + e.what());
        }
        levels.push_back({image.width, image.height, std::move(image.rgba)});
        while (levels.back().w > 1 || levels.back().h > 1) {
            const Level& a = levels.back();
            Level b{std::max(a.w / 2, 1u), std::max(a.h / 2, 1u), {}};
            b.rgba.resize(static_cast<std::size_t>(b.w) * b.h * 4);
            for (std::uint32_t y = 0; y < b.h; ++y)
                for (std::uint32_t x = 0; x < b.w; ++x)
                    for (int c = 0; c < 4; ++c) {
                        const std::uint32_t x0 = std::min(2 * x, a.w - 1), x1 = std::min(2 * x + 1, a.w - 1), y0 = std::min(2 * y, a.h - 1), y1 = std::min(2 * y + 1, a.h - 1);
                        const auto at = [&](std::uint32_t px, std::uint32_t py) { return a.rgba[(static_cast<std::size_t>(py) * a.w + px) * 4 + c]; };
                        b.rgba[(static_cast<std::size_t>(y) * b.w + x) * 4 + c] = static_cast<std::uint8_t>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
                    }
            levels.push_back(std::move(b));
        }
    }
    std::array<double, 4> one(const Level& l, double u, double v) const {
        const double x = (u - std::floor(u)) * l.w - .5, y = (1 - (v - std::floor(v))) * l.h - .5;
        const double fx = std::floor(x), fy = std::floor(y), tx = x - fx, ty = y - fy;
        const auto wrap = [](double i, std::uint32_t n) { return static_cast<std::size_t>((static_cast<std::int64_t>(i) % n + n) % n); };
        const std::size_t x0 = wrap(fx, l.w), x1 = wrap(fx + 1, l.w), y0 = wrap(fy, l.h), y1 = wrap(fy + 1, l.h);
        std::array<double, 4> out{};
        for (int c = 0; c < 4; ++c)
            out[c] = ((l.rgba[(y0 * l.w + x0) * 4 + c] * (1 - tx) + l.rgba[(y0 * l.w + x1) * 4 + c] * tx) * (1 - ty) +
                      (l.rgba[(y1 * l.w + x0) * 4 + c] * (1 - tx) + l.rgba[(y1 * l.w + x1) * 4 + c] * tx) * ty) / 255;
        return out;
    }
    // `texels`: how many texels of the full map lie along one sample.
    std::array<double, 4> at(double u, double v, double part_of_side) const {
        const double texels = part_of_side * std::sqrt(static_cast<double>(levels[0].w) * levels[0].h);
        const double level = std::clamp(std::log2(std::max(texels, 1.0)), 0.0, static_cast<double>(levels.size() - 1));
        const auto low = static_cast<std::size_t>(level);
        std::array<double, 4> a = one(levels[low], u, v);
        if (low + 1 < levels.size() && level > low) {
            const auto b = one(levels[low + 1], u, v);
            for (int c = 0; c < 4; ++c) a[c] += (b[c] - a[c]) * (level - low);
        }
        return a;
    }
};

struct Surface {
    const Map *base{}, *normal{}, *orm{}, *emissive{};
    D3 color{}, glow{};
    double roughness{}, metallic{}, cutoff{-1};
    bool two_sided{};
};

struct Triangle {
    std::array<D3, 3> p, n, t;
    std::array<double, 3> side{1, 1, 1};
    std::array<fbx::Double2, 3> uv{};
    std::uint32_t surface{};
    double uv_per_metre{};  // the root of the UV area over the area
};

// How a triangle lies in a picture: every sample is a ray, and the place on the triangle is where the ray meets it.
struct View {
    D3 eye, right, up, ahead;
    bool parallel{};
    double scale{}, middle_x{}, middle_y{};  // samples: per metre, or per unit of the slope
    int w{}, h{};
    double near_plane{}, far_plane{std::numeric_limits<double>::infinity()};

    D3 local(const D3& p) const {
        const D3 d = p - eye;
        return {dot(d, right), dot(d, up), dot(d, ahead)};
    }
    std::array<double, 2> on(const D3& q) const {
        const double s = parallel ? scale : scale / q[2];
        return {middle_x + q[0] * s, middle_y - q[1] * s};
    }
    void ray(double x, double y, D3& from, D3& way) const {
        const double a = (x - middle_x) / scale, b = (middle_y - y) / scale;
        if (parallel) from = eye + right * a + up * b, way = ahead;
        else from = eye, way = ahead + right * a + up * b;  // the length along `ahead` is 1, so that the way is the depth
    }
};

bool meet(const Triangle& t, const D3& from, const D3& way, double& depth, double& u, double& v) {
    const D3 a = t.p[1] - t.p[0], b = t.p[2] - t.p[0], h = cross(way, b);
    const double d = dot(a, h);
    if (std::abs(d) < 1e-24) return false;
    const D3 s = from - t.p[0], q = cross(s, a);
    u = dot(s, h) / d, v = dot(way, q) / d, depth = dot(b, q) / d;
    return true;
}

std::array<double, 2> uv_at(const Triangle& t, double u, double v) {
    const double w = 1 - u - v;
    return {t.uv[0][0] * w + t.uv[1][0] * u + t.uv[2][0] * v, t.uv[0][1] * w + t.uv[1][1] * u + t.uv[2][1] * v};
}

// The nearest triangle and its depth for every sample. With `rows`, from the first to before the last row only.
void raster(const View& view, const std::vector<Triangle>& triangles, const std::vector<Surface>& surfaces, int row0, int row1, std::vector<float>& depth, std::vector<std::int32_t>* face) {
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        const Triangle& t = triangles[i];
        std::array<D3, 4> q;
        int n = 0;
        std::array<D3, 3> l{view.local(t.p[0]), view.local(t.p[1]), view.local(t.p[2])};
        if (view.parallel) {
            for (const D3& p : l) q[n++] = p;
        } else {
            const double z = view.near_plane;
            for (int k = 0; k < 3; ++k) {
                const D3 &a = l[k], &b = l[(k + 1) % 3];
                if (a[2] >= z) q[n++] = a;
                if ((a[2] >= z) != (b[2] >= z)) q[n++] = a + (b - a) * ((z - a[2]) / (b[2] - a[2])), q[n - 1][2] = z;
            }
            if (n < 3) continue;
        }
        std::array<std::array<double, 2>, 4> s;
        double x_low = 1e300, x_high = -1e300, y_low = 1e300, y_high = -1e300;
        for (int k = 0; k < n; ++k) {
            s[k] = view.on(q[k]);
            x_low = std::min(x_low, s[k][0]), x_high = std::max(x_high, s[k][0]), y_low = std::min(y_low, s[k][1]), y_high = std::max(y_high, s[k][1]);
        }
        if (!(x_high >= 0 && x_low <= view.w && y_high >= row0 && y_low <= row1)) continue;
        const int y0 = std::max(static_cast<int>(std::ceil(std::max(y_low - .5, -1.0))), row0), y1 = std::min(static_cast<int>(std::floor(std::min(y_high - .5, view.h + 1.0))), row1 - 1);
        const Surface& look = surfaces[t.surface];
        double area = 0;
        for (int k = 0; k < n; ++k) area += s[k][0] * s[(k + 1) % n][1] - s[(k + 1) % n][0] * s[k][1];
        if (std::abs(area) < 1e-14) continue;
        const double turn = area > 0 ? 1 : -1;
        for (int y = y0; y <= y1; ++y) {
            // The span of the row inside the polygon.
            double from = std::max(x_low, 0.0), to = std::min(x_high, static_cast<double>(view.w));
            const double cy = y + .5;
            bool none = false;
            for (int k = 0; k < n && !none; ++k) {
                const auto &a = s[k], &b = s[(k + 1) % n];
                // (b - a) x (p - a) * turn >= 0
                const double dy = (b[1] - a[1]) * turn, c = (b[0] - a[0]) * turn * (cy - a[1]);
                if (dy > 0) to = std::min(to, a[0] + c / dy);
                else if (dy < 0) from = std::max(from, a[0] + c / dy);
                else none = c < 0;
            }
            if (none || from > to) continue;
            const int x0 = std::max(static_cast<int>(std::ceil(from - .5)), 0), x1 = std::min(static_cast<int>(std::floor(to - .5)), view.w - 1);
            for (int x = x0; x <= x1; ++x) {
                D3 start, way;
                double z, u, v;
                view.ray(x + .5, cy, start, way);
                if (!meet(t, start, way, z, u, v) || z > view.far_plane || z < view.near_plane) continue;
                const std::size_t at = static_cast<std::size_t>(y) * view.w + x;
                if (static_cast<float>(z) >= depth[at]) continue;
                if (look.cutoff >= 0 && look.base) {
                    const auto place = uv_at(t, u, v);
                    const double part = t.uv_per_metre * (view.parallel ? 1 : z) / view.scale;
                    if (look.base->at(place[0], place[1], part)[3] < look.cutoff) continue;
                }
                depth[at] = static_cast<float>(z);
                if (face) (*face)[at] = static_cast<std::int32_t>(i);
            }
        }
    }
}

struct Shadow {
    View view;
    std::vector<float> depth;
    double texel{};

    bool lit(const D3& p) const {
        const D3 q = view.local(p);
        const auto s = view.on(q);
        const int x = static_cast<int>(std::floor(s[0])), y = static_cast<int>(std::floor(s[1]));
        if (x < 0 || y < 0 || x >= view.w || y >= view.h) return true;
        return q[2] <= depth[static_cast<std::size_t>(y) * view.w + x] + texel;
    }
    // Between the four texels round the place, and the ring of them: a soft edge.
    double soft(const D3& p) const {
        const D3 q = view.local(p);
        const auto s = view.on(q);
        double sum = 0;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                const int x = static_cast<int>(std::floor(s[0] + i)), y = static_cast<int>(std::floor(s[1] + j));
                sum += x < 0 || y < 0 || x >= view.w || y >= view.h || q[2] <= depth[static_cast<std::size_t>(y) * view.w + x] + 2 * texel;
            }
        return sum / 9;
    }
};

} // namespace

void on_threads(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& work) {
    std::atomic<std::size_t> next{0};
    std::exception_ptr fault;
    std::mutex guard;
    const auto run = [&] {
        try {
            for (std::size_t i; (i = next++) < count;) work(i);
        } catch (...) {
            const std::lock_guard hold(guard);
            if (!fault) fault = std::current_exception();
            next = count;
        }
    };
    std::vector<std::thread> more;
    for (unsigned i = 1; i < threads && i < count; ++i) more.emplace_back(run);
    run();
    for (std::thread& t : more) t.join();
    if (fault) std::rethrow_exception(fault);
}

std::vector<fbx::Mat4> pose_bones(const fbx::Scene& scene, const FigurePose& pose) {
    const std::size_t n = scene.bones.size();
    const fbx::Clip* clip = nullptr;
    for (const fbx::Clip& c : scene.clips)
        if (!pose.clip.empty() && c.name == pose.clip) clip = &c;
    if (!pose.clip.empty() && !clip) throw std::invalid_argument("no clip " + pose.clip + " in the document");
    if (clip && pose.frame > clip->frames) throw std::invalid_argument("clip " + pose.clip + " ends at frame " + std::to_string(clip->frames) + ", asked for " + std::to_string(pose.frame));
    for (const auto& [name, place] : pose.bones)
        if (std::none_of(scene.bones.begin(), scene.bones.end(), [&name = name](const fbx::Bone& b) { return b.name == name; })) throw std::invalid_argument("no bone " + name + " in the document");
    std::vector<fbx::Mat4> out(n);
    for (std::size_t b = 0; b < n; ++b) {
        const fbx::Bone& bone = scene.bones[b];
        fbx::Mat4 local;
        if (clip) {
            const std::size_t at = static_cast<std::size_t>(pose.frame) * n + b;
            local = fbx::compose(clip->translation[at], clip->rotation[at], clip->scale.empty() ? D3{1, 1, 1} : clip->scale[at]);
        } else {
            local = bone.parent < 0 ? bone.rest : fbx::multiply(fbx::inverse_rigid(scene.bones[static_cast<std::size_t>(bone.parent)].rest), bone.rest);
        }
        if (const auto given = pose.bones.find(bone.name); given != pose.bones.end()) {
            if (given->second.rotation) {
                const D3 at{local[3], local[7], local[11]};
                local = fbx::compose(at, *given->second.rotation, {1, 1, 1});
            }
            if (given->second.translation)
                for (int k = 0; k < 3; ++k) local[static_cast<std::size_t>(k) * 4 + 3] = (*given->second.translation)[k];
        }
        out[b] = bone.parent < 0 ? local : fbx::multiply(out[static_cast<std::size_t>(bone.parent)], local);
    }
    return out;
}

fbx::Scene posed_scene(const fbx::Scene& scene, const std::vector<fbx::Mat4>& bones) {
    if (bones.size() != scene.bones.size()) throw std::invalid_argument("a pose needs one matrix for each bone");
    std::vector<fbx::Mat4> move(bones.size());
    for (std::size_t b = 0; b < bones.size(); ++b) move[b] = fbx::multiply(bones[b], fbx::inverse_rigid(scene.bones[b].rest));
    fbx::Scene out = scene;
    for (fbx::Mesh& mesh : out.meshes) {
        if (!mesh.skin) continue;
        std::vector<fbx::Mat4> blend(mesh.positions.size());
        for (std::size_t v = 0; v < mesh.positions.size(); ++v) {
            fbx::Mat4 m{};
            double sum = 0;
            for (std::uint32_t i = mesh.skin->offsets[v]; i < mesh.skin->offsets[v + 1]; ++i) {
                const fbx::SkinWeight& w = mesh.skin->weights[i];
                sum += w.weight;
                for (int k = 0; k < 16; ++k) m[k] += w.weight * move[w.bone][k];
            }
            if (sum > 0)
                for (double& x : m) x /= sum;
            else
                m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            blend[v] = m;
            const D3 p = mesh.positions[v];
            for (int k = 0; k < 3; ++k) mesh.positions[v][k] = m[k * 4] * p[0] + m[k * 4 + 1] * p[1] + m[k * 4 + 2] * p[2] + m[k * 4 + 3];
        }
        const auto turn = [&](D3& n, std::size_t v) {  // by the cofactors, right for an uneven scale too
            const fbx::Mat4& m = blend[v];
            const D3 a{m[0], m[1], m[2]}, b{m[4], m[5], m[6]}, c{m[8], m[9], m[10]};
            n = unit({dot(cross(b, c), n), dot(cross(c, a), n), dot(cross(a, b), n)});
        };
        for (std::size_t c = 0; c < mesh.corner_normals.size(); ++c) turn(mesh.corner_normals[c], mesh.corners[c]);
        for (std::size_t v = 0; v < mesh.vertex_normals.size(); ++v) turn(mesh.vertex_normals[v], v);
        for (std::size_t c = 0; c < mesh.corner_tangents.size(); ++c) {
            const fbx::Mat4& m = blend[mesh.corners[c]];
            fbx::Double4& t = mesh.corner_tangents[c];
            const D3 to = unit({m[0] * t[0] + m[1] * t[1] + m[2] * t[2], m[4] * t[0] + m[5] * t[1] + m[6] * t[2], m[8] * t[0] + m[9] * t[1] + m[10] * t[2]});
            t = {to[0], to[1], to[2], t[3]};
        }
    }
    return out;
}

struct FigureScene::State {
    FigureOptions options;
    std::vector<Triangle> triangles;
    std::vector<Surface> surfaces;
    std::map<std::string, std::unique_ptr<Map>> maps;
    D3 middle{};
    double radius{};
    std::vector<Shadow> dome, round;
    std::vector<D3> dome_way, round_way;

    Shadow shadow(const D3& toward, int side) const {
        Shadow s;
        const D3 across = unit(cross(std::abs(toward[2]) > .9 ? D3{1, 0, 0} : D3{0, 0, 1}, toward));
        s.view = {middle + toward * (2 * radius), across, cross(toward, across), toward * -1.0, true, side / (2.02 * radius), side / 2.0, side / 2.0, side, side, 0};
        s.texel = 2.02 * radius / side;
        s.depth.assign(static_cast<std::size_t>(side) * side, std::numeric_limits<float>::infinity());
        return s;
    }
};

FigureScene::~FigureScene() = default;

FigureScene::FigureScene(fbx::Scene scene, const std::filesystem::path& folder, const FigureOptions& options) : state_(std::make_unique<State>()) {
    State& st = *state_;
    st.options = options;
    const auto map = [&](const std::string& name) -> const Map* {
        if (name.empty()) return nullptr;
        auto& slot = st.maps[name];
        if (!slot) slot = std::make_unique<Map>(folder / std::filesystem::path(std::u8string(name.begin(), name.end())));
        return slot.get();
    };
    const Surface clay{nullptr, nullptr, nullptr, nullptr, {.50, .47, .45}, {}, .62, 0, -1, true};
    if (options.painted)
        for (const fbx::Material& m : scene.materials)
            st.surfaces.push_back({map(m.base_color_map), map(m.normal_map), map(m.orm_map), map(m.emissive_map), m.base_color,
                                   m.emissive_color * m.emissive_factor, m.roughness, m.metallic, m.alpha_cutoff.value_or(-1), m.two_sided});
    st.surfaces.push_back(clay);
    const auto plain = static_cast<std::uint32_t>(st.surfaces.size() - 1);

    for (const fbx::Mesh& mesh : scene.meshes) {
        const bool own = !mesh.corner_normals.empty() || !mesh.vertex_normals.empty();
        std::vector<D3> smooth;
        if (!own) {  // points at one place share one normal, so that a seam of the UV is no edge
            std::vector<std::uint32_t> order(mesh.positions.size()), place(order.size());
            for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](auto a, auto b) { return mesh.positions[a] < mesh.positions[b]; });
            std::uint32_t places = 0;
            for (std::size_t i = 0; i < order.size(); ++i) place[order[i]] = i && mesh.positions[order[i]] != mesh.positions[order[i - 1]] ? ++places : places;
            std::vector<D3> sum(places + std::size_t{1});
            for (std::size_t f = 0; f < mesh.face_count(); ++f)
                for (std::uint32_t c = mesh.face_offsets[f] + 2; c < mesh.face_offsets[f + 1]; ++c) {
                    const std::uint32_t t[3] = {mesh.corners[mesh.face_offsets[f]], mesh.corners[c - 1], mesh.corners[c]};
                    const D3 n = cross(mesh.positions[t[1]] - mesh.positions[t[0]], mesh.positions[t[2]] - mesh.positions[t[0]]);
                    for (const std::uint32_t v : t) sum[place[v]] = sum[place[v]] + n;
                }
            smooth.resize(mesh.positions.size());
            for (std::size_t v = 0; v < smooth.size(); ++v) smooth[v] = unit(sum[place[v]]);
        }
        const std::vector<fbx::Double2>* uv = mesh.uv_layers.empty() ? nullptr : &mesh.uv_layers[0].values;
        const std::size_t first = st.triangles.size();
        // The tangents of the corners that share a point, a UV and a side are evened, as MikkTSpace does.
        using Key = std::tuple<std::uint32_t, double, double, bool>;
        std::map<Key, D3> tangents;
        const bool relief = options.painted && uv && mesh.corner_tangents.empty() && std::any_of(st.surfaces.begin(), st.surfaces.end(), [](const Surface& s) { return s.normal; });
        std::vector<std::array<Key, 3>> keys;
        for (std::size_t f = 0; f < mesh.face_count(); ++f)
            for (std::uint32_t c = mesh.face_offsets[f] + 2; c < mesh.face_offsets[f + 1]; ++c) {
                const std::uint32_t at[3] = {mesh.face_offsets[f], c - 1, c};
                Triangle t;
                for (int k = 0; k < 3; ++k) {
                    const std::uint32_t v = mesh.corners[at[k]];
                    t.p[k] = mesh.positions[v];
                    t.n[k] = !mesh.corner_normals.empty() ? mesh.corner_normals[at[k]] : own ? mesh.vertex_normals[v] : smooth[v];
                    if (uv) t.uv[k] = (*uv)[at[k]];
                    if (!mesh.corner_tangents.empty()) {
                        const fbx::Double4& w = mesh.corner_tangents[at[k]];
                        t.t[k] = {w[0], w[1], w[2]}, t.side[k] = w[3];
                    }
                }
                t.surface = plain;
                if (options.painted && !mesh.materials.empty()) t.surface = mesh.materials[mesh.face_materials.empty() ? 0 : mesh.face_materials[f]];
                const D3 e = t.p[1] - t.p[0], g = t.p[2] - t.p[0], n = cross(e, g);
                const double u1 = t.uv[1][0] - t.uv[0][0], v1 = t.uv[1][1] - t.uv[0][1], u2 = t.uv[2][0] - t.uv[0][0], v2 = t.uv[2][1] - t.uv[0][1], area = u1 * v2 - u2 * v1;
                t.uv_per_metre = std::sqrt(std::abs(area) / std::max(std::sqrt(dot(n, n)), 1e-20));
                if (relief) {
                    const D3 along = (e * v2 - g * v1) * (area < 0 ? -1.0 : 1.0);
                    std::array<Key, 3> key;
                    for (int k = 0; k < 3; ++k) {
                        key[k] = {mesh.corners[at[k]], t.uv[k][0], t.uv[k][1], area < 0};
                        tangents[key[k]] = tangents[key[k]] + along;
                        t.side[k] = area < 0 ? -1 : 1;
                    }
                    keys.push_back(key);
                }
                st.triangles.push_back(t);
            }
        for (std::size_t i = 0; i < keys.size(); ++i)
            for (int k = 0; k < 3; ++k) st.triangles[first + i].t[k] = unit(tangents[keys[i][k]]);
    }
    if (st.triangles.empty()) throw std::invalid_argument("the document has no face to draw");

    D3 lo = st.triangles[0].p[0], hi = lo;
    for (const Triangle& t : st.triangles)
        for (const D3& p : t.p)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    st.middle = (lo + hi) * .5;
    st.radius = std::max(std::sqrt(dot(hi - lo, hi - lo)) / 2, 1e-6);
    for (std::uint32_t i = 0; i < options.dome; ++i) {  // evenly over the sky and a little below the horizon, for what the floor throws back
        const double z = 1 - (i + .5) / options.dome * 1.45, a = i * std::numbers::pi * (3 - std::sqrt(5.0)), r = std::sqrt(std::max(1 - z * z, 0.0));
        st.dome_way.push_back({r * std::cos(a), r * std::sin(a), z});
        st.dome.push_back(st.shadow(st.dome_way.back(), 768));
    }
    on_threads(st.dome.size(), options.threads, [&](std::size_t i) { raster(st.dome[i].view, st.triangles, st.surfaces, 0, st.dome[i].view.h, st.dome[i].depth, nullptr); });
    for (std::uint32_t i = 0; options.round && i < options.dome * 2; ++i) {  // evenly over the whole ball
        const double z = 1 - (i + .5) / options.dome, a = i * std::numbers::pi * (3 - std::sqrt(5.0)), r = std::sqrt(std::max(1 - z * z, 0.0));
        st.round_way.push_back({r * std::cos(a), r * std::sin(a), z});
        st.round.push_back(st.shadow(st.round_way.back(), 768));
    }
    on_threads(st.round.size(), options.threads, [&](std::size_t i) { raster(st.round[i].view, st.triangles, st.surfaces, 0, st.round[i].view.h, st.round[i].depth, nullptr); });
}

FigureImage FigureScene::draw(const FigureCamera& c) const {
    const State& st = *state_;
    const FigureOptions& o = st.options;
    const int n = static_cast<int>(o.samples);
    const double side = c.fit == FigureCamera::Fit::width ? c.pixels_x : c.fit == FigureCamera::Fit::height ? c.pixels_y : std::max(c.pixels_x, c.pixels_y);
    View view{c.eye, c.right, c.up, c.back * -1.0, c.parallel, (c.parallel ? side / c.width : c.lens / c.sensor * side) * n, (c.pixels_x / 2.0 - c.shift_x * side) * n,
              (c.pixels_y / 2.0 + c.shift_y * side) * n, static_cast<int>(c.pixels_x) * n, static_cast<int>(c.pixels_y) * n, c.near_plane};
    if (c.far_plane > 0) view.far_plane = c.far_plane;
    const std::size_t cells = static_cast<std::size_t>(view.w) * view.h;
    std::vector<float> depth(cells, std::numeric_limits<float>::infinity());
    std::vector<std::int32_t> face(cells, -1);
    constexpr int band = 64;
    on_threads(static_cast<std::size_t>((view.h + band - 1) / band), o.threads,
               [&](std::size_t i) { raster(view, st.triangles, st.surfaces, static_cast<int>(i) * band, std::min(static_cast<int>(i + 1) * band, view.h), depth, &face); });

    const auto lamp = [&](double x, double y, double z) { return unit(c.right * x + c.up * y + c.back * z); };
    const bool rake = c.light == FigureCamera::Light::rake, unlit = c.light == FigureCamera::Light::unlit, even = unlit || c.light == FigureCamera::Light::flat;
    const D3 key = c.key ? unit(*c.key) : rake ? lamp(-1, .38, .22) : lamp(-.6, .7, .65), fill = lamp(.85, .05, .5), rim = lamp(.45, .55, -.75);
    Shadow dark = st.shadow(key, 2048);
    if (!even) on_threads(static_cast<std::size_t>(2048 / band), o.threads, [&](std::size_t i) { raster(dark.view, st.triangles, st.surfaces, static_cast<int>(i) * band, static_cast<int>(i + 1) * band, dark.depth, nullptr); });

    struct Lamp {
        D3 way;
        double strength, wide;  // the breadth of what it mirrors in, as the cosine width
    };
    const Lamp lamps[3] = {{key, rake ? 3.2 : 2.6, .05}, {fill, rake ? 0 : .55, .12}, {rim, rake ? 0 : .9, .05}};
    const double air = rake ? .07 : .62;
    const std::vector<Shadow>& dome = even ? st.round : st.dome;
    const std::vector<D3>& dome_way = even ? st.round_way : st.dome_way;
    const auto sky = [](double z) { return z > 0 ? .55 + .45 * z : .55 * std::pow(1 + z, 2.0) + .10; };

    FigureImage image{c.pixels_x, c.pixels_y, std::vector<std::uint8_t>(static_cast<std::size_t>(c.pixels_x) * c.pixels_y * 4), 0, {c.pixels_x, c.pixels_y, 0, 0}};
    on_threads(c.pixels_y, o.threads, [&](std::size_t py) {
        for (std::uint32_t px = 0; px < c.pixels_x; ++px) {
            D3 sum{};
            int hit = 0;
            for (int i = 0; i < n * n; ++i) {
                const int x = static_cast<int>(px) * n + i % n, y = static_cast<int>(py) * n + i / n;
                const std::int32_t f = face[static_cast<std::size_t>(y) * view.w + x];
                if (f < 0) continue;
                ++hit;
                const Triangle& t = st.triangles[static_cast<std::size_t>(f)];
                const Surface& look = st.surfaces[t.surface];
                D3 from, way;
                double z, u, v;
                view.ray(x + .5, y + .5, from, way);
                meet(t, from, way, z, u, v);
                const double w = 1 - u - v;
                const D3 p = from + way * z, eye = unit(way) * -1.0;
                D3 flat = unit(cross(t.p[1] - t.p[0], t.p[2] - t.p[0]));
                D3 normal = unit(t.n[0] * w + t.n[1] * u + t.n[2] * v);
                const auto uv = uv_at(t, u, v);
                const double part = t.uv_per_metre * (view.parallel ? 1 : z) / view.scale;
                if (look.normal) {
                    const D3 along = t.t[0] * w + t.t[1] * u + t.t[2] * v, tangent = unit(along - normal * dot(along, normal)), across = cross(normal, tangent) * t.side[0];
                    const auto m = look.normal->at(uv[0], uv[1], part);
                    const double a = m[0] * 2 - 1, b = (m[1] * 2 - 1) * (o.directx ? -1 : 1);
                    normal = unit(tangent * a + across * b + normal * std::max(m[2] * 2 - 1, .05));
                }
                if (dot(flat, eye) < 0) flat = flat * -1.0, normal = normal * -1.0;
                if (const double back = dot(normal, eye); back < .02) normal = unit(normal + eye * (.02 - back));
                D3 color = look.color, glow = look.glow;
                double rough = look.roughness, metal = look.metallic, hollow = 1;
                if (look.base) {
                    const auto m = look.base->at(uv[0], uv[1], part);
                    color = {linear(m[0]), linear(m[1]), linear(m[2])};
                }
                if (look.orm) {
                    const auto m = look.orm->at(uv[0], uv[1], part);
                    hollow = m[0], rough = m[1], metal = m[2];
                }
                if (look.emissive) {
                    const auto m = look.emissive->at(uv[0], uv[1], part);
                    for (int k = 0; k < 3; ++k) glow[k] *= linear(m[k]);
                }
                if (unlit) {
                    for (int k = 0; k < 3; ++k) sum[k] += screen(std::clamp(color[k], 0.0, 1.0)) * 255;
                    continue;
                }
                rough = std::clamp(rough, .06, 1.0);

                const D3 lifted = p + flat * (1.5 * dark.texel);
                double open[3] = {!even && dot(flat, key) > 0 ? dark.soft(lifted) : 0.0, 1, 1};
                double soft = 0, whole = 0, seen = 0;
                for (std::size_t d = 0; d < dome.size(); ++d) {
                    const double facing = dot(normal, dome_way[d]);
                    if (facing <= 0) continue;
                    const double weight = facing * sky(dome_way[d][2]);
                    whole += facing;
                    if (dot(flat, dome_way[d]) > 0 && dome[d].lit(p + flat * (1.5 * dome[d].texel))) soft += weight, seen += facing;
                }
                if (whole > 0) soft /= whole, seen /= whole;
                else soft = sky(normal[2]), seen = 1;
                open[1] = open[2] = std::min(1.0, seen * 1.3);

                if (even) {
                    for (int k = 0; k < 3; ++k) sum[k] += screen(std::clamp(color[k] * seen * hollow + glow[k], 0.0, 1.0)) * 255;
                    continue;
                }

                double light = air * soft * hollow;
                const double facing = std::clamp(dot(normal, eye), .02, 1.0);
                const D3 mirror = unit(normal * (2 * facing) - eye);
                const double spread = rough * rough;
                double shine = air * sky(mirror[2]) * seen * hollow;
                for (int k = 0; k < 3; ++k) {
                    const double in = std::max(dot(normal, lamps[k].way), 0.0);
                    light += lamps[k].strength / std::numbers::pi * in * open[k];
                    const double breadth = lamps[k].wide + spread * .8;
                    shine += lamps[k].strength * .32 / breadth * std::exp((dot(mirror, lamps[k].way) - 1) / (breadth * .55)) * open[k] * std::min(1.0, in * 6);
                }
                // How much a surface mirrors at this angle and roughness (Karis' fit of the split sum).
                const double r0 = 1 - rough, r1 = -.0275 * rough + .0425, r2 = -.572 * rough + 1.04, r3 = .022 * rough - .04;
                const double a4 = std::min(r0 * r0, std::exp2(-9.28 * facing)) * r0 + r1, sa = -1.04 * a4 + r2, sb = 1.04 * a4 + r3;
                for (int k = 0; k < 3; ++k) {
                    const double f0 = .04 + (color[k] - .04) * metal;
                    const double c0 = color[k] * (1 - metal) * light + (f0 * sa + sb) * shine + glow[k];
                    const double tone = c0 < .7 ? c0 : .7 + .3 * (1 - std::exp(-(c0 - .7) / .3));  // the brightest run out softly
                    sum[k] += screen(std::clamp(tone, 0.0, 1.0)) * 255;
                }
            }
            std::uint8_t* out = image.rgba.data() + (py * c.pixels_x + px) * 4;
            for (int k = 0; k < 3; ++k) out[k] = static_cast<std::uint8_t>(std::lround((sum[k] + o.ground[k] * (n * n - hit)) / (n * n)));
            out[3] = static_cast<std::uint8_t>(std::lround(255.0 * hit / (n * n)));
        }
    });
    for (std::uint32_t y = 0; y < image.height; ++y)
        for (std::uint32_t x = 0; x < image.width; ++x)
            if (image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4 + 3] >= 128) {
                ++image.covered;
                image.box = {std::min(image.box[0], x), std::min(image.box[1], y), std::max(image.box[2], x + 1), std::max(image.box[3], y + 1)};
            }
    if (!image.covered) image.box = {};
    return image;
}

} // namespace uzasset
