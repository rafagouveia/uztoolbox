#include "uzasset/blend_read.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <numbers>
#include <set>
#include <stdexcept>
#include <unordered_map>

#include "uzasset/blend_normals.hpp"

namespace uzasset::blend {
namespace {

namespace fs = std::filesystem;
using fbx::Double3;
using fbx::Double4;
using fbx::Mat4;

[[noreturn]] void bad(const std::string& what) { throw std::runtime_error("blend: " + what); }

constexpr Mat4 kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

// ---- Matrices, by rows ----

Mat4 moved(double x, double y, double z) { return {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z, 0, 0, 0, 1}; }
Mat4 scaled(double x, double y, double z) { return {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1}; }

double determinant(const Mat4& m) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
}

Mat4 inverse(const Mat4& m, const std::string& of) {
    const double d = determinant(m);
    if (!(std::abs(d) > 1e-30)) bad(of + " has no size in one direction");
    Mat4 o = kIdentity;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int a = (c + 1) % 3, b = (c + 2) % 3, e = (r + 1) % 3, f = (r + 2) % 3;
            o[r * 4 + c] = (m[a * 4 + e] * m[b * 4 + f] - m[a * 4 + f] * m[b * 4 + e]) / d;
        }
    for (int r = 0; r < 3; ++r) o[r * 4 + 3] = -(o[r * 4] * m[3] + o[r * 4 + 1] * m[7] + o[r * 4 + 2] * m[11]);
    return o;
}

Mat4 turned(const Double4& xyzw) {
    const double n = std::sqrt(xyzw[0] * xyzw[0] + xyzw[1] * xyzw[1] + xyzw[2] * xyzw[2] + xyzw[3] * xyzw[3]);
    return n > 0 ? fbx::compose({0, 0, 0}, xyzw, {1, 1, 1}) : kIdentity;
}

Mat4 about(Double3 axis, double angle) {
    const double n = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!(n > 0)) return kIdentity;
    const double s = std::sin(angle / 2) / n;
    return turned({axis[0] * s, axis[1] * s, axis[2] * s, std::cos(angle / 2)});
}

// The three angles are applied in the order of the letters: XYZ turns about X first. Modes 1 to 6.
Mat4 euler(const Double3& angles, int mode) {
    static constexpr int kOrder[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    if (mode < 1 || mode > 6) bad("rotation mode " + std::to_string(mode) + " is not known");
    Mat4 m = kIdentity;
    for (const int axis : kOrder[mode - 1]) {
        Double3 a{};
        a[axis] = 1;
        m = fbx::multiply(about(a, angles[axis]), m);
    }
    return m;
}

struct Transform {
    Double3 location{}, euler{}, scale{1, 1, 1}, axis{0, 1, 0};
    Double4 wxyz{1, 0, 0, 0};
    double angle = 0;
    int mode = 0;

    Mat4 rotation() const {
        if (mode == 0) return turned({wxyz[1], wxyz[2], wxyz[3], wxyz[0]});
        return mode == -1 ? about(axis, angle) : blend::euler(euler, mode);
    }
    Mat4 matrix() const {
        return fbx::multiply(moved(location[0], location[1], location[2]), fbx::multiply(rotation(), scaled(scale[0], scale[1], scale[2])));
    }
};

// The matrix without its scale, and the scale: the lengths of the columns.
Double3 split_scale(Mat4& m) {
    Double3 scale{};
    for (int c = 0; c < 3; ++c) {
        scale[c] = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
        if (!(scale[c] > 0)) bad("a bone has no size in one direction");
        for (int r = 0; r < 3; ++r) m[r * 4 + c] /= scale[c];
    }
    return scale;
}

Double4 quaternion_of(const Mat4& m) {
    const double t[4] = {1 + m[0] - m[5] - m[10], 1 - m[0] + m[5] - m[10], 1 - m[0] - m[5] + m[10], 1 + m[0] + m[5] + m[10]};
    const double a = m[9] - m[6], b = m[2] - m[8], c = m[4] - m[1], d = m[1] + m[4], e = m[2] + m[8], f = m[6] + m[9];
    const Double4 rows[4] = {{t[0], d, e, a}, {d, t[1], f, b}, {e, f, t[2], c}, {a, b, c, t[3]}};
    Double4 q = rows[std::max_element(t, t + 4) - t];
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (double& v : q) v /= n;
    return q;
}

// ---- Curves ----

struct Key {
    double t{}, v{}, lt{}, lv{}, rt{}, rv{};
    int how{};  // 0 constant, 1 linear, 2 Bezier
};

struct Curve {
    std::string path;
    int element{};
    bool linear_outside{}, acts{true};
    std::vector<Key> keys;
    std::string unknown;  // why it cannot be computed

    double at(double t) const {
        const Key &first = keys.front(), &last = keys.back();
        if (t <= first.t) return t == first.t ? first.v : outside(t, first, keys.size() > 1 ? &keys[1] : nullptr, true);
        if (t >= last.t) return t == last.t ? last.v : outside(t, last, keys.size() > 1 ? &keys[keys.size() - 2] : nullptr, false);
        const std::size_t i = static_cast<std::size_t>(std::upper_bound(keys.begin(), keys.end(), t, [](double x, const Key& k) { return x < k.t; }) - keys.begin());
        const Key &a = keys[i - 1], &b = keys[i];
        if (t == a.t || a.how == 0) return a.v;
        const double span = b.t - a.t;
        if (a.how == 1) return a.v + (b.v - a.v) * (t - a.t) / span;
        // A handle that reaches further than the other key is shortened to it, each by itself.
        const auto cut = [span](double reach) { return reach > span ? span / reach : 1; };
        const double right = cut(std::abs(a.rt - a.t)), left = cut(std::abs(b.t - b.lt));
        const double x1 = (a.rt - a.t) * right, y1 = a.v + (a.rv - a.v) * right, x2 = span - (b.t - b.lt) * left, y2 = b.v - (b.v - b.lv) * left;
        const auto bezier = [](double p0, double p1, double p2, double p3, double s) {
            const double r = 1 - s;
            return r * r * r * p0 + 3 * r * r * s * p1 + 3 * r * s * s * p2 + s * s * s * p3;
        };
        double low = 0, high = 1;
        for (int step = 0; step < 60; ++step) {
            const double mid = (low + high) / 2;
            (bezier(0, x1, x2, span, mid) < t - a.t ? low : high) = mid;
        }
        return bezier(a.v, y1, y2, b.v, (low + high) / 2);
    }

private:
    double outside(double t, const Key& end, const Key* next, bool before) const {
        if (!linear_outside || end.how == 0) return end.v;
        if (end.how == 1) return next && next->t != end.t ? end.v + (next->v - end.v) / (next->t - end.t) * (t - end.t) : end.v;
        const double dt = before ? end.lt - end.t : end.rt - end.t, dv = before ? end.lv - end.v : end.rv - end.v;
        return dt != 0 ? end.v + dv / dt * (t - end.t) : end.v;
    }
};

struct Clip {
    std::string name;
    double first{}, last{};
    std::vector<Curve> curves;
    std::vector<fbx::Marker> markers;
    std::string unknown;
    std::size_t slots{};
    bool moves_object{};
};

struct Bone {
    std::string name;
    int parent = -1;
    Mat4 rest{}, step{};  // to the armature; to the parent
    int flag{}, scale_mode{}, mode{};
    double length{};
};

const char* type_name(int type) {
    static const std::map<int, const char*> names{{0, "EMPTY"}, {1, "MESH"}, {2, "CURVE"}, {3, "SURFACE"}, {4, "FONT"}, {5, "META"}, {10, "LIGHT"}, {11, "CAMERA"}, {22, "LATTICE"}, {25, "ARMATURE"}, {27, "CURVES"}};
    const auto at = names.find(type);
    return at == names.end() ? "of another kind" : at->second;
}

const std::map<int, const char*>& modifier_names() {
    static const std::map<int, const char*> names{{1, "SUBSURF"}, {8, "ARMATURE"}, {33, "SOLIDIFY"}};
    return names;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return {s.begin(), s.end()};
}
std::string utf8_forward(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return {s.begin(), s.end()};
}
fs::path path_of(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// ---- The file ----

struct Layer {
    std::string name;
    int type{}, domain{}, storage{};
    std::string_view bytes;

    std::size_t width() const {
        static const std::map<int, std::size_t> sizes{{0, 1}, {1, 1}, {2, 4}, {3, 4}, {4, 8}, {5, 4}, {6, 8}, {7, 12}, {8, 16}, {9, 4}, {10, 16}};
        const auto at = sizes.find(type);
        return at == sizes.end() ? 0 : at->second;
    }
    // One value for each of n elements; a single stored value holds for all.
    template <class T>
    std::vector<T> values(std::size_t n) const {
        if (sizeof(T) != width()) bad("the values of " + name + " have another size");
        std::vector<T> out(n);
        if (storage == 0 && bytes.size() >= n * sizeof(T)) {
            if (n) std::memcpy(out.data(), bytes.data(), n * sizeof(T));
        } else if (storage == 1 && bytes.size() >= sizeof(T)) {
            T one;
            std::memcpy(&one, bytes.data(), sizeof(T));
            std::fill(out.begin(), out.end(), one);
        } else {
            bad("the values of " + name + " are missing");
        }
        return out;
    }
};

using Corner = std::array<float, 2>;
using Point = std::array<float, 3>;

class Reader {
public:
    Reader(const File& file, const fs::path& path) : f(file), path_(fs::absolute(path).lexically_normal()) {
        if (const auto linked = f.with_code("LI"); !linked.empty()) bad("it takes data from another file, " + f.text(*linked[0], "name"));
        const auto global = f.with_code("GLOB");
        const Block* scene = global.empty() ? nullptr : f.follow(*global[0], "curscene");
        if (!scene) bad("no scene");
        scene_ = scene;
        out.unit = has(*scene, "unit.scale_length") ? f.number(*scene, "unit.scale_length") : 1;
        if (!(out.unit > 0)) bad("the unit of the scene is no length");
        frame_ = has(*scene, "r.cfra") ? f.number(*scene, "r.cfra") : 0;
        std::string view = has(*global[0], "cur_view_layer") ? f.text(*global[0], "cur_view_layer") : "";
        const auto layers = f.chain(*scene, "view_layers");
        const Block* layer = nullptr;
        for (const Block* l : layers)
            if (f.text(*l, "name") == view) layer = l;
        if (!layer && !layers.empty()) layer = layers[0];
        if (layer)
            for (const Block* base : f.chain(*layer, "object_bases"))
                if (const Block* o = f.follow(*base, "object"); o && whole(*base, "flag") & 16) shown_.insert(o);
        objects_ = f.with_code("OB");
    }

    ReadResult out;

    void skeleton() {
        for (const Block* o : objects_)
            if (whole(*o, "type") == 25) {
                if (rig_) bad("two skeletons: " + id(*rig_) + ", " + id(*o));
                rig_ = o;
            }
        if (!rig_) return;
        rig_data_ = f.follow(*rig_, "data");
        if (!rig_data_) bad(id(*rig_) + " has no skeleton");
        std::function<void(const Block&, int)> walk = [&](const Block& b, int parent) {
            Bone bone;
            bone.name = f.text(b, "name");
            bone.parent = parent;
            bone.rest = columns(b, "arm_mat");
            bone.step = parent < 0 ? bone.rest : fbx::multiply(inverse(bones_[static_cast<std::size_t>(parent)].rest, bone.name), bone.rest);
            bone.flag = whole(b, "flag");
            bone.scale_mode = whole(b, "inherit_scale_mode", 0);
            bone.length = f.number(b, "length");
            const int own = static_cast<int>(bones_.size());
            if (!order_.emplace(bone.name, own).second) bad("two bones are called " + bone.name);
            bones_.push_back(bone);
            for (const Block* child : f.chain(b, "childbase")) walk(*child, own);
        };
        for (const Block* b : f.chain(*rig_data_, "bonebase")) walk(*b, -1);
        if (const Block* pose = f.follow(*rig_, "pose"))
            for (const Block* p : f.chain(*pose, "chanbase")) {
                const auto at = order_.find(f.text(*p, "name"));
                if (at == order_.end()) continue;
                bones_[static_cast<std::size_t>(at->second)].mode = whole(*p, "rotmode");
                if (whole_pointer(*p, "constraints.first") && constrained_.empty()) constrained_ = at->first;
            }
    }

    void write_bones() {
        if (!rig_) return;
        const Mat4 world = world_of(*rig_);
        bool connected = false;
        for (const Bone& b : bones_) {
            fbx::Bone bone;
            bone.name = b.name;
            bone.parent = b.parent;
            bone.deform = !(b.flag & 4096);
            bone.rest = fbx::multiply(world, b.rest);
            if (determinant(bone.rest) <= 0) bad("the skeleton " + id(*rig_) + " is mirrored by its object");
            bone.length = b.length * split_scale(bone.rest)[1] * out.unit;
            bone.rest = fbx::nearest_rotation(bone.rest);
            for (const int i : {3, 7, 11}) bone.rest[static_cast<std::size_t>(i)] = fbx::multiply(world, b.rest)[static_cast<std::size_t>(i)] * out.unit;
            connected = connected || (b.flag & 16 && b.parent >= 0);
            out.scene.bones.push_back(bone);
        }
        if (connected) note("which bones are connected to their parent");
        std::string sets;
        if (has(*rig_data_, "collections"))      // the stored list; "collection_array" is an address of the running program in some files
            for (const Block* c : f.chain(*rig_data_, "collections")) sets += (sets.empty() ? "" : ", ") + f.text(*c, "name");
        if (!sets.empty()) note("bone collections: " + sets);
        for (const auto& [key, value] : properties(*rig_data_)) note("armature property " + key);
    }

    void write_objects(const ReadOptions& options) {
        std::vector<const Block*> meshes;
        for (const Block* o : objects_) {
            const int type = whole(*o, "type");
            ObjectFacts facts;
            facts.name = id(*o);
            facts.type = type_name(type);
            facts.shown = shown_.contains(o);
            facts.rendered = !(whole(*o, "restrictflag", 0) & 4);
            for (const auto& [key, value] : properties(*o))
                if (value) facts.texts[key] = *value;
            const Block* parent = f.follow(*o, "parent");
            if (parent) facts.parent = id(*parent);
            if (hangs_from_bone(*o)) {
                facts.bone = hangs_from_bone(*o) == o ? f.text(*o, "parsubstr") : "";
                if (type == 0) socket(*o);
            } else {
                facts.world = metres(world_of(*o));
            }
            out.objects.push_back(facts);
            if (type == 1) meshes.push_back(o);
            else if (type != 25 && !(type == 0 && hangs_from_bone(*o))) note("object " + id(*o) + ": " + type_name(type));
        }
        if (options.visible_only) {
            std::vector<const Block*> kept;
            for (const Block* o : meshes)
                if (shown_.contains(o) && !(whole(*o, "restrictflag", 0) & 4)) kept.push_back(o);
            if (!kept.empty()) {
                for (const Block* o : meshes)
                    if (std::find(kept.begin(), kept.end(), o) == kept.end()) note("object " + id(*o) + ": not shown, left out");
                meshes = kept;
            }
        }
        for (const Block* o : meshes) mesh(*o);
    }

    void write_clips(const ReadOptions& options) {
        const auto actions = f.with_code("AC");
        if (!rig_ || bones_.empty()) {
            for (const Block* a : actions) note("action without a skeleton: " + id(*a));
            return;
        }
        std::vector<const Block*> kept;
        for (const Block* a : actions)
            if (options.only.empty() || std::find(options.only.begin(), options.only.end(), id(*a)) != options.only.end()) kept.push_back(a);
        if (kept.empty()) return;
        if (!constrained_.empty()) bad("bone " + constrained_ + " has a constraint, which moves it in the clips and is not computed here");
        if (const Block* data = f.follow(*rig_, "adt"); data && (whole_pointer(*data, "nla_tracks.first") || whole_pointer(*data, "drivers.first")))
            bad("the skeleton has NLA tracks or drivers, which are not computed here");
        const double fps = f.number(*scene_, "r.frs_sec") / f.number(*scene_, "r.frs_sec_base");
        for (const Block* a : kept) {
            Clip clip = action(*a);
            if (!clip.moves_object) {
                note("action " + clip.name + ": it moves no object");
                continue;
            }
            if (clip.slots > 1) note("action " + clip.name + ": every slot but the first");
            if (!clip.unknown.empty()) bad("action " + clip.name + ": " + clip.unknown);
            if (clip.first != 0 || clip.last != std::floor(clip.last) || clip.last < 0)
                bad("clip " + clip.name + " runs from frame " + std::to_string(clip.first) + " to " + std::to_string(clip.last) + ", not from 0 to a whole frame");
            fbx::Clip c;
            c.name = clip.name;
            c.fps = fps;
            c.frames = static_cast<std::uint32_t>(clip.last);
            c.markers = clip.markers;
            const Animated animated = attach(clip, true);
            for (std::uint32_t frame = 0; frame <= c.frames; ++frame) {
                const Mat4 world = rig_world(animated, frame);
                const std::vector<BonePose> poses = pose(animated, frame);
                for (std::size_t i = 0; i < bones_.size(); ++i) {
                    if (!poses[i].unknown.empty()) bad("clip " + clip.name + ", frame " + std::to_string(frame) + ", bone " + bones_[i].name + ": " + poses[i].unknown);
                    const int p = bones_[i].parent;
                    Mat4 local = p < 0 ? fbx::multiply(world, poses[i].matrix) : fbx::multiply(inverse(poses[static_cast<std::size_t>(p)].matrix, bones_[i].name), poses[i].matrix);
                    if (determinant(local) <= 0) bad("clip " + clip.name + ": bone " + bones_[i].name + " is mirrored");
                    c.translation.push_back({local[3] * out.unit, local[7] * out.unit, local[11] * out.unit});
                    c.scale.push_back(split_scale(local));
                    c.rotation.push_back(quaternion_of(local));
                }
            }
            out.scene.clips.push_back(std::move(c));
        }
    }

    // ---- The pose ----

    struct Animated {
        std::vector<std::vector<const Curve*>> bones;
        std::vector<const Curve*> object;
    };

    Clip action_called(const std::string& name) {
        for (const Block* a : f.with_code("AC"))
            if (id(*a) == name) return action(*a);
        bad("no action " + name);
    }

    Animated attach(const Clip& clip, bool notes) {
        Animated a;
        a.bones.resize(bones_.size());
        const std::set<std::string> known{"location", "rotation_quaternion", "rotation_euler", "rotation_axis_angle", "scale"};
        for (const Curve& c : clip.curves) {
            if (!c.acts || c.keys.empty()) continue;
            std::string property = c.path, bone;
            const std::string start = "pose.bones[\"";
            int at = -1;
            if (c.path.starts_with(start)) {
                std::size_t i = start.size();
                for (; i < c.path.size() && c.path[i] != '"'; ++i) {
                    if (c.path[i] == '\\' && i + 1 < c.path.size()) ++i;
                    bone += c.path[i];
                }
                property = i + 3 <= c.path.size() ? c.path.substr(i + 3) : "";
                const auto found = order_.find(bone);
                if (found == order_.end()) {
                    if (notes) note("action " + clip.name + ": keys of " + bone + ", which is no bone");
                    continue;
                }
                at = found->second;
            }
            if (!known.contains(property)) {
                if (property == "rotation_mode" || property.starts_with("delta_")) bad("action " + clip.name + ": keys for " + c.path + " are not computed here");
                if (notes) note("action " + clip.name + ": keys for " + c.path);
                continue;
            }
            if (!c.unknown.empty()) bad("action " + clip.name + ", " + c.path + ": " + c.unknown);
            (at < 0 ? a.object : a.bones[static_cast<std::size_t>(at)]).push_back(&c);
        }
        return a;
    }

    static void apply(Transform& t, const std::vector<const Curve*>& curves, double frame) {
        for (const Curve* c : curves) {
            const double v = c->at(frame);
            const auto e = static_cast<std::size_t>(c->element);
            const std::string name = c->path.substr(c->path.rfind('.') + 1);  // the last word also of an object's own path
            if (name == "location" && e < 3) t.location[e] = v;
            else if (name == "scale" && e < 3) t.scale[e] = v;
            else if (name == "rotation_euler" && e < 3) t.euler[e] = v;
            else if (name == "rotation_quaternion" && e < 4) t.wxyz[e] = v;
            else if (name == "rotation_axis_angle" && e < 4) (e ? t.axis[e - 1] : t.angle) = v;
        }
    }

    std::vector<BonePose> pose(const Animated& a, double frame) const {
        std::vector<BonePose> all(bones_.size());
        for (std::size_t i = 0; i < bones_.size(); ++i) {
            const Bone& b = bones_[i];
            Transform t;
            t.mode = b.mode;
            apply(t, a.bones[i], frame);
            if (b.parent >= 0 && b.flag & 16) t.location = {0, 0, 0};  // connected: it cannot leave its parent
            all[i].bone = b.name;
            const bool moves = t.location != Double3{0, 0, 0};
            const Mat4 above = b.parent < 0 ? kIdentity : all[static_cast<std::size_t>(b.parent)].matrix;
            if (b.flag & 4194304 && moves) all[i].unknown = "its location does not follow its own axes";
            if (b.parent >= 0) {
                Mat4 turn = above;
                const Double3 size = split_scale(turn);
                if (b.scale_mode != 0 && std::max({std::abs(size[0] - 1), std::abs(size[1] - 1), std::abs(size[2] - 1)}) > 1e-5)
                    all[i].unknown = "its parent is scaled, and it does not inherit the full scale";
                if (b.flag & 512) {
                    const Mat4& rest = bones_[static_cast<std::size_t>(b.parent)].rest;
                    double off = 0;
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 3; ++c) off = std::max(off, std::abs(turn[static_cast<std::size_t>(r * 4 + c)] - rest[static_cast<std::size_t>(r * 4 + c)]));
                    if (off > 1e-5) all[i].unknown = "its parent is turned, and it does not inherit the rotation";
                }
            }
            if (b.parent >= 0 && !all[static_cast<std::size_t>(b.parent)].unknown.empty()) all[i].unknown = "its parent is not known";
            all[i].basis = t.matrix();
            all[i].matrix = fbx::multiply(fbx::multiply(above, b.step), all[i].basis);
        }
        return all;
    }

    Mat4 rig_world(const Animated& a, double frame) { return a.object.empty() ? world_of(*rig_) : world_of(*rig_, &a.object, frame); }

    void need_rig() {
        skeleton();
        if (!rig_) bad("no skeleton");
    }

private:
    const File& f;
    fs::path path_;
    const Block* scene_{};
    double frame_{};
    std::set<const Block*> shown_;
    std::vector<const Block*> objects_;
    const Block* rig_{};
    const Block* rig_data_{};
    std::vector<Bone> bones_;
    std::unordered_map<std::string, int> order_;
    std::string constrained_;
    std::map<const Block*, std::uint32_t> materials_;
    std::set<const Block*> in_work_;
    mutable std::map<std::pair<int, std::string>, bool> known_;

    void note(std::string what) {
        if (std::find(out.notes.begin(), out.notes.end(), what) == out.notes.end()) out.notes.push_back(std::move(what));
    }

    // ---- Members ----

    bool has(const Block& b, std::string_view path) const {
        const auto [at, is_new] = known_.try_emplace({b.structure, std::string(path)}, false);
        if (is_new) {
            int structure = b.structure;
            at->second = true;
            for (std::size_t start = 0; at->second && start <= path.size();) {
                const std::size_t dot = std::min(path.find('.', start), path.size());
                if (structure < 0) {
                    at->second = false;
                    break;
                }
                const Structure& s = f.dna().structures[static_cast<std::size_t>(structure)];
                const auto member = s.index.find(std::string(path.substr(start, dot - start)));
                at->second = member != s.index.end();
                if (at->second) structure = s.members[member->second].structure;
                start = dot + 1;
            }
        }
        return at->second;
    }
    int whole(const Block& b, std::string_view path) const { return static_cast<int>(f.number(b, path)); }
    int whole(const Block& b, std::string_view path, int otherwise) const { return has(b, path) ? whole(b, path) : otherwise; }
    std::uint64_t whole_pointer(const Block& b, std::string_view path) const { return has(b, path) ? f.pointer(b, path) : 0; }
    // A list that the file may not know at all: its structure table says what can be in it, so a missing one is empty.
    std::vector<const Block*> stored(const Block& b, std::string_view path) const { return has(b, path) ? f.chain(b, path) : std::vector<const Block*>{}; }
    std::string id(const Block& b) const {
        const std::string s = f.text(b, "id.name");
        return s.size() > 2 ? s.substr(2) : "";
    }
    Double3 three(const Block& b, std::string_view path, Double3 otherwise = {}) const {
        if (!has(b, path)) return otherwise;
        return {f.number(b, path, 0, 0), f.number(b, path, 0, 1), f.number(b, path, 0, 2)};
    }
    Mat4 columns(const Block& b, std::string_view path) const {
        Mat4 m{};
        for (std::size_t i = 0; i < 16; ++i) m[(i % 4) * 4 + i / 4] = f.number(b, path, 0, i);
        return m;
    }
    std::string raw_text(const Block& b, std::string_view path) const {
        const Block* t = f.follow(b, path);
        if (!t) return "";
        const std::string_view all = f.content(*t);
        return std::string(all.substr(0, all.find('\0')));
    }
    // An array of pointers with its count.
    std::vector<const Block*> list(const Block& b, std::string_view path, std::string_view count) const {
        std::vector<const Block*> all;
        const int n = whole(b, count);
        const Block* pointers = f.follow(b, path);
        if (n <= 0) return all;
        if (!pointers) bad("the list " + std::string(path) + " is missing");
        const std::string_view bytes = f.content(*pointers);
        if (bytes.size() < static_cast<std::size_t>(n) * 8) bad("the list " + std::string(path) + " is too short");
        for (int i = 0; i < n; ++i) {
            std::uint64_t old;
            std::memcpy(&old, bytes.data() + i * 8, 8);
            all.push_back(f.meant(*pointers, old));
        }
        return all;
    }
    std::vector<std::pair<std::string, std::optional<std::string>>> properties(const Block& b) const {
        std::vector<std::pair<std::string, std::optional<std::string>>> all;
        const Block* group = has(b, "id.properties") ? f.follow(b, "id.properties") : nullptr;
        if (!group) return all;
        for (const Block* p : f.chain(*group, "data.group")) {
            std::optional<std::string> value;
            if (whole(*p, "type") == 0) value = raw_text(*p, "data.pointer");
            all.emplace_back(f.text(*p, "name"), value);
        }
        return all;
    }

    // ---- Objects ----

    const Block* hangs_from_bone(const Block& o) const {
        const Block* at = &o;
        for (std::size_t n = 0; at; ++n) {
            if (n > objects_.size()) bad("the parents of " + id(o) + " run in a circle");
            const Block* parent = f.follow(*at, "parent");
            if (!parent) return nullptr;
            const int how = whole(*at, "partype", 0) & 15;
            if (how == 7) return at;
            if (how != 0) bad("object " + id(*at) + " is tied to its parent in a way that is not read here");
            at = parent;
        }
        return nullptr;
    }

    Mat4 metres(Mat4 m) const {
        for (const std::size_t i : {3u, 7u, 11u}) m[i] *= out.unit;
        return m;
    }

    Mat4 local_of(const Block& o, const std::vector<const Curve*>* curves, double frame) {
        Transform t, d;
        t.location = three(o, "loc");
        t.euler = three(o, "rot");
        t.axis = three(o, "rotAxis", {0, 1, 0});
        t.angle = has(o, "rotAngle") ? f.number(o, "rotAngle") : 0;
        t.scale = three(o, "size", {1, 1, 1});
        if (has(o, "quat"))
            for (std::size_t i = 0; i < 4; ++i) t.wxyz[i] = f.number(o, "quat", 0, i);
        t.mode = whole(o, "rotmode");
        if (curves) apply(t, *curves, frame);
        d.location = three(o, "dloc");
        d.euler = three(o, "drot");
        d.axis = three(o, "drotAxis", {0, 1, 0});
        d.angle = has(o, "drotAngle") ? f.number(o, "drotAngle") : 0;
        d.scale = three(o, "dscale", {1, 1, 1});
        if (has(o, "dquat"))
            for (std::size_t i = 0; i < 4; ++i) d.wxyz[i] = f.number(o, "dquat", 0, i);
        d.mode = t.mode;
        for (std::size_t i = 0; i < 3; ++i) {
            t.location[i] += d.location[i];
            t.scale[i] *= d.scale[i];
        }
        return fbx::multiply(moved(t.location[0], t.location[1], t.location[2]), fbx::multiply(fbx::multiply(d.rotation(), t.rotation()), scaled(t.scale[0], t.scale[1], t.scale[2])));
    }

    // Where an object stands in the frame in which the file was saved, or where the given curves put it.
    Mat4 world_of(const Block& o, const std::vector<const Curve*>* curves = nullptr, double frame = 0) {
        if (!in_work_.insert(&o).second) bad("the parents of " + id(o) + " run in a circle");
        if (whole_pointer(o, "constraints.first")) bad("object " + id(o) + " has a constraint, which is not computed here");
        Clip own;
        Animated held;
        if (const Block* data = has(o, "adt") ? f.follow(o, "adt") : nullptr; data && !curves) {
            for (const Block* d : stored(*data, "drivers"))
                for (const char* p : {"location", "rotation", "scale", "delta_"})
                    if (raw_text(*d, "rna_path").starts_with(p)) bad("object " + id(o) + " is moved by a driver, which is not computed here");
            if (whole_pointer(*data, "nla_tracks.first") && &o != rig_) bad("object " + id(o) + " has NLA tracks, which are not computed here");
            if (const Block* a = f.follow(*data, "action")) {
                own = action(*a, whole(*data, "slot_handle", 0));
                std::erase_if(own.curves, [](const Curve& c) { return c.path.starts_with("pose.bones["); });
                held = attach(own, false);
                if (!held.object.empty()) {
                    curves = &held.object;
                    frame = frame_;
                }
            }
        }
        Mat4 m = local_of(o, curves, frame);
        if (const Block* parent = f.follow(o, "parent")) {
            const int how = whole(o, "partype", 0) & 15;
            if (how == 7) bad("object " + id(o) + " hangs from a bone and has no place of its own");
            if (how != 0) bad("object " + id(o) + " is tied to its parent in a way that is not read here");
            m = fbx::multiply(world_of(*parent), fbx::multiply(columns(o, "parentinv"), m));
        }
        in_work_.erase(&o);
        return m;
    }

    void socket(const Block& o) {
        Mat4 m = local_of(o, nullptr, 0);
        const Block* at = &o;
        for (;; at = f.follow(*at, "parent")) {
            m = fbx::multiply(at == &o ? columns(*at, "parentinv") : fbx::multiply(columns(*at, "parentinv"), local_of(*at, nullptr, 0)), m);
            if (whole_pointer(*at, "constraints.first")) bad("object " + id(*at) + " has a constraint, which is not computed here");
            if ((whole(*at, "partype", 0) & 15) == 7) break;
        }
        const std::string name = f.text(*at, "parsubstr");
        const auto bone = order_.find(name);
        if (f.follow(*at, "parent") != rig_ || bone == order_.end()) bad("object " + id(*at) + " hangs from " + name + ", which is no bone of the skeleton");
        const Bone& b = bones_[static_cast<std::size_t>(bone->second)];
        // From the end of the bone, or, with "relative parenting", moved as the bone moves from its rest.
        m = fbx::multiply(b.flag & 8388608 ? inverse(b.rest, b.name) : moved(0, b.length, 0), m);
        out.sockets.push_back({id(o), name, metres(m)});
    }

    // ---- Meshes ----

    std::vector<Layer> layers(const Block& mesh) const {
        std::vector<Layer> all;
        const int n = whole(mesh, "attribute_storage.dna_attributes_num");
        const Block* list = f.follow(mesh, "attribute_storage.dna_attributes");
        if (n > 0 && (!list || list->count < static_cast<std::size_t>(n))) bad("mesh " + id(mesh) + ": its attributes are missing");
        for (std::size_t i = 0; i < static_cast<std::size_t>(std::max(n, 0)); ++i) {
            Layer l;
            const Block* name = f.follow(*list, "name", i);
            if (!name) bad("mesh " + id(mesh) + ": an attribute without a name");
            const std::string_view text = f.content(*name);
            l.name = std::string(text.substr(0, text.find('\0')));
            l.type = static_cast<int>(f.number(*list, "data_type", i));
            l.domain = static_cast<int>(f.number(*list, "domain", i));
            l.storage = static_cast<int>(f.number(*list, "storage_type", i));
            if (const Block* holder = f.follow(*list, "data", i))
                if (const Block* data = f.follow(*holder, "data")) l.bytes = f.content(*data);
            all.push_back(std::move(l));
        }
        return all;
    }

    void mesh(const Block& o) {
        const Block* data = f.follow(o, "data");
        if (!data) bad("object " + id(o) + " has no mesh");
        const std::string node = id(o), name = id(*data);
        if (whole(o, "restrictflag", 0) & 5) note("object " + node + ": that it was hidden");
        if (const Block* key = has(*data, "key") ? f.follow(*data, "key") : nullptr; key && f.chain(*key, "block").size() > 1) bad(node + " has blend shapes");
        const auto points = static_cast<std::size_t>(whole(*data, "totvert")), edges = static_cast<std::size_t>(whole(*data, "totedge")),
                   faces = static_cast<std::size_t>(whole(*data, "totpoly")), corners = static_cast<std::size_t>(whole(*data, "totloop"));
        if (!faces) {
            note("object " + node + ": a mesh without polygons");
            return;
        }
        if (hangs_from_bone(o)) bad("mesh " + node + " hangs from a bone; that is not read here");

        bool moves = false;
        for (const Block* m = f.follow(o, "modifiers.first"); m;) {
            const std::string at = has(*m, "modifier.next") ? "modifier." : "";
            const int type = whole(*m, at + "type");
            if (type == 8 && rig_ && f.follow(*m, "object") == rig_) {
                moves = true;
            } else {
                const auto known = modifier_names().find(type);
                note("object " + node + ": modifier " + f.text(*m, at + "name") + " (" + (known == modifier_names().end() ? "type " + std::to_string(type) : known->second) + "), not applied");
            }
            m = f.follow(*m, at + "next");
        }
        if (const Block* parent = f.follow(o, "parent"); parent && parent != rig_) note("object " + node + ": its parent " + id(*parent));

        const Mat4 place = world_of(o);
        if (determinant(place) <= 0) bad(node + " is mirrored by its object");
        const Mat4 back = inverse(place, node);
        fbx::Mesh out_mesh;
        out_mesh.name = name;
        out_mesh.node = node;

        const std::vector<Layer> all = layers(*data);
        const auto layer = [&](std::string_view wanted) -> const Layer* {
            for (const Layer& l : all)
                if (l.name == wanted) return &l;
            return nullptr;
        };
        const auto needed = [&](std::string_view wanted) -> const Layer& {
            const Layer* l = layer(wanted);
            if (!l) bad("mesh " + name + " has no " + std::string(wanted));
            return *l;
        };
        const std::vector<Point> stored = needed("position").values<Point>(points);
        for (const Point& p : stored)
            out_mesh.positions.push_back({(place[0] * p[0] + place[1] * p[1] + place[2] * p[2] + place[3]) * out.unit,
                                          (place[4] * p[0] + place[5] * p[1] + place[6] * p[2] + place[7]) * out.unit,
                                          (place[8] * p[0] + place[9] * p[1] + place[10] * p[2] + place[11]) * out.unit});
        const std::vector<std::int32_t> corner_vertex = needed(".corner_vert").values<std::int32_t>(corners);
        for (const std::int32_t v : corner_vertex)
            if (v < 0 || static_cast<std::size_t>(v) >= points) bad("mesh " + name + ": a corner without a point");
        out_mesh.corners.assign(corner_vertex.begin(), corner_vertex.end());
        const Block* starts = f.follow(*data, "poly_offset_indices");
        if (!starts || f.content(*starts).size() < (faces + 1) * 4) bad("mesh " + name + " has no faces");
        std::vector<std::int32_t> offsets(faces + 1);
        std::memcpy(offsets.data(), f.content(*starts).data(), offsets.size() * 4);
        if (offsets[0] != 0 || static_cast<std::size_t>(offsets[faces]) != corners || !std::is_sorted(offsets.begin(), offsets.end())) bad("mesh " + name + ": its faces do not follow each other");
        out_mesh.face_offsets.assign(offsets.begin(), offsets.end());

        std::vector<std::uint8_t> flat(faces);
        if (const Layer* l = layer("sharp_face")) flat = l->values<std::uint8_t>(faces);
        for (const std::uint8_t s : flat) out_mesh.face_smooth.push_back(s ? 0 : 1);
        normals(out_mesh, all, stored, offsets, corner_vertex, flat, edges, back);

        for (const Layer& l : all) {
            const bool hidden = l.name.starts_with(".");
            if (l.type == 6 && l.domain == 3 && !hidden) {
                fbx::UvLayer uv;
                uv.name = l.name;
                for (const Corner& v : l.values<Corner>(corners)) uv.values.push_back({v[0], v[1]});
                out_mesh.uv_layers.push_back(std::move(uv));
            } else if ((l.type == 9 || l.type == 10) && (l.domain == 0 || l.domain == 3) && !hidden) {
                out_mesh.color_layers.push_back(colors(l, points, corners, corner_vertex));
            } else if (l.name == "sharp_edge" || l.name == "uv_seam") {
                note("mesh " + name + ": the marks " + l.name);
            } else if (hidden || l.name == "position" || l.name == "sharp_face" || l.name == "material_index" || l.name == "custom_normal") {
                continue;
            } else if ((l.domain == 0 || l.domain == 2) && (l.type == 0 || l.type == 1 || l.type == 3 || l.type == 5)) {
                fbx::Attribute a;
                a.name = l.name;
                a.domain = l.domain == 2 ? fbx::Attribute::Domain::face : fbx::Attribute::Domain::vertex;
                a.kind = l.type == 0 ? fbx::Attribute::Kind::flag : l.type == 5 ? fbx::Attribute::Kind::real : fbx::Attribute::Kind::whole;
                const std::size_t n = l.domain == 2 ? faces : points;
                const auto take = [&](const auto& values) { a.values.assign(values.begin(), values.end()); };
                if (l.type == 0) take(l.values<std::uint8_t>(n));
                else if (l.type == 1) take(l.values<std::int8_t>(n));
                else if (l.type == 3) take(l.values<std::int32_t>(n));
                else take(l.values<float>(n));
                out_mesh.attributes.push_back(std::move(a));
            } else {
                note("mesh " + name + ": attribute " + l.name);
            }
        }

        for (const Block* owner : {&o, data})
            for (const auto& [key, value] : properties(*owner)) {
                if (!value) note(id(*owner) + ": property " + key + " is no text");
                else if (const auto [at, is_new] = out_mesh.properties.emplace(key, *value); !is_new && at->second != *value) bad(node + " and its mesh have two texts called " + key);
            }

        slots(o, *data, out_mesh);
        if (!out_mesh.materials.empty()) {
            std::vector<std::int32_t> of(faces);
            if (const Layer* l = layer("material_index")) of = l->values<std::int32_t>(faces);
            out_mesh.face_materials.assign(of.begin(), of.end());
        }
        skin(node, *data, moves, points, out_mesh);
        out.scene.meshes.push_back(std::move(out_mesh));
    }

    static fbx::ColorLayer colors(const Layer& l, std::size_t points, std::size_t corners, const std::vector<std::int32_t>& corner_vertex) {
        fbx::ColorLayer c;
        c.name = l.name;
        const std::size_t n = l.domain == 0 ? points : corners;
        std::vector<Double4> values(n);
        if (l.type == 9) {
            const auto bytes = l.values<std::array<std::uint8_t, 4>>(n);
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t k = 0; k < 4; ++k) values[i][k] = bytes[i][k] / 255.0;
        } else {  // linear in the file, the document holds what the screen shows
            const auto linear = l.values<std::array<float, 4>>(n);
            for (std::size_t i = 0; i < n; ++i)
                for (std::size_t k = 0; k < 4; ++k) {
                    const double v = linear[i][k];
                    values[i][k] = k == 3 ? v : v <= 0.0031308 ? std::max(v, 0.0) * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
                }
        }
        if (l.domain == 3) {
            c.values = std::move(values);
        } else {
            c.values.reserve(corners);
            for (const std::int32_t v : corner_vertex) c.values.push_back(values[static_cast<std::size_t>(v)]);
        }
        return c;
    }

    // Normals per corner when edges or faces part them or the mesh brings its own; else per vertex, the mean of the faces by their angle.
    void normals(fbx::Mesh& m, const std::vector<Layer>& all, const std::vector<Point>& points, const std::vector<std::int32_t>& offsets, const std::vector<std::int32_t>& corner_vertex,
                 const std::vector<std::uint8_t>& flat, std::size_t edges, const Mat4& back) const {
        const std::size_t faces = flat.size(), corners = corner_vertex.size();
        const auto layer = [&](std::string_view wanted) -> const Layer* {
            for (const Layer& l : all)
                if (l.name == wanted) return &l;
            return nullptr;
        };
        const auto placed = [&](const Double3& n) {
            Double3 r{};
            for (std::size_t c = 0; c < 3; ++c) r[c] = n[0] * back[c] + n[1] * back[4 + c] + n[2] * back[8 + c];
            const double l = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
            if (l > 0)
                for (double& v : r) v /= l;
            return r;
        };
        const auto per_face = [&](const auto& of) {
            for (std::size_t face = 0; face < faces; ++face) {
                const Double3 n = placed(of(face));
                for (std::int32_t c = offsets[face]; c < offsets[face + 1]; ++c) m.corner_normals.push_back(n);
            }
        };
        const Layer* own = layer("custom_normal");
        if (own && own->type == 7) {
            const std::size_t n = own->domain == 0 ? points.size() : own->domain == 2 ? faces : corners;
            const std::vector<Point> values = own->values<Point>(n);
            const auto at = [&](std::size_t i) { return Double3{values[i][0], values[i][1], values[i][2]}; };
            if (own->domain == 0)
                for (std::size_t i = 0; i < n; ++i) m.vertex_normals.push_back(placed(at(i)));
            else if (own->domain == 2) per_face(at);
            else if (own->domain == 3)
                for (std::size_t i = 0; i < n; ++i) m.corner_normals.push_back(placed(at(i)));
            else bad("normals per edge are not read here");
            return;
        }
        if (own && (own->type != 2 || own->domain != 3)) bad("mesh " + m.name + ": normals in a form that is not read here");
        std::vector<std::uint8_t> sharp(edges);
        if (const Layer* l = layer("sharp_edge")) sharp = l->values<std::uint8_t>(edges);
        const auto any = [](const std::vector<std::uint8_t>& v) { return std::any_of(v.begin(), v.end(), [](std::uint8_t s) { return s != 0; }); };
        const auto every = [](const std::vector<std::uint8_t>& v) { return !v.empty() && std::all_of(v.begin(), v.end(), [](std::uint8_t s) { return s != 0; }); };
        const auto face_normal = [&](std::size_t face) {
            const std::int32_t start = offsets[face], n = offsets[face + 1] - start;
            const Point& o = points[static_cast<std::size_t>(corner_vertex[static_cast<std::size_t>(start)])];
            Double3 sum{};
            for (std::int32_t i = 1; i + 1 < n; ++i) {
                const Point &p = points[static_cast<std::size_t>(corner_vertex[static_cast<std::size_t>(start + i)])], &q = points[static_cast<std::size_t>(corner_vertex[static_cast<std::size_t>(start + i + 1)])];
                const double a[3] = {double(p[0]) - o[0], double(p[1]) - o[1], double(p[2]) - o[2]}, b[3] = {double(q[0]) - o[0], double(q[1]) - o[1], double(q[2]) - o[2]};
                sum[0] += a[1] * b[2] - a[2] * b[1];
                sum[1] += a[2] * b[0] - a[0] * b[2];
                sum[2] += a[0] * b[1] - a[1] * b[0];
            }
            const double l = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
            return l > 0 ? Double3{sum[0] / l, sum[1] / l, sum[2] / l} : Double3{0, 0, 1};
        };
        if (!own && (every(flat) || every(sharp))) return per_face(face_normal);
        if (!own && !any(flat) && !any(sharp)) {
            std::vector<Double3> sums(points.size(), Double3{});
            for (std::size_t face = 0; face < faces; ++face) {
                const Double3 n = face_normal(face);
                const std::int32_t start = offsets[face], count = offsets[face + 1] - start;
                const auto point = [&](std::int32_t i) { return static_cast<std::size_t>(corner_vertex[static_cast<std::size_t>(start + (i + count) % count)]); };
                for (std::int32_t i = 0; i < count; ++i) {
                    Double3 a{}, b{};
                    for (std::size_t k = 0; k < 3; ++k) {
                        a[k] = double(points[point(i - 1)][k]) - points[point(i)][k];
                        b[k] = double(points[point(i + 1)][k]) - points[point(i)][k];
                    }
                    const Double3 x{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
                    const double angle = std::atan2(std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
                    for (std::size_t k = 0; k < 3; ++k) sums[point(i)][k] += n[k] * angle;
                }
            }
            for (std::size_t i = 0; i < sums.size(); ++i) {
                Double3 n = sums[i];
                if (n == Double3{}) n = {points[i][0], points[i][1], points[i][2]};  // no face there: away from the origin
                m.vertex_normals.push_back(placed(n));
            }
            return;
        }
        const Layer* edge_of = layer(".corner_edge");
        if (!edge_of) bad("mesh " + m.name + " has no .corner_edge");
        const std::vector<std::int32_t> corner_edge = edge_of->values<std::int32_t>(corners);
        for (const std::int32_t e : corner_edge)
            if (e < 0 || static_cast<std::size_t>(e) >= edges) bad("mesh " + m.name + ": a corner without an edge");
        std::vector<std::array<std::int16_t, 2>> pairs(corners);
        if (own) pairs = own->values<std::array<std::int16_t, 2>>(corners);
        const NormalSurface surface{points, offsets, corner_vertex, corner_edge, edges, flat};
        for (const Double3& n : unpack_normals(surface, sharp, pairs)) m.corner_normals.push_back(placed(n));
    }

    void skin(const std::string& node, const Block& mesh, bool moves, std::size_t points, fbx::Mesh& m) {
        std::vector<int> bone_of;
        std::string others;
        std::size_t left = 0;
        if (!has(mesh, "vertex_group_names")) return;
        for (const Block* g : f.chain(mesh, "vertex_group_names")) {
            const std::string name = f.text(*g, "name");
            const auto at = order_.find(name);
            bone_of.push_back(moves && at != order_.end() ? at->second : -1);
            if (bone_of.back() < 0 && ++left <= 12) others += (others.empty() ? "" : ", ") + name;
        }
        if (bone_of.empty()) return;
        if (left) note("object " + node + ": vertex groups that no bone moves: " + others + (left > 12 ? " ..." : ""));
        if (left == bone_of.size()) return;
        const Block* held = nullptr;
        if (const Block* layer = f.follow(mesh, "vdata.layers"))
            for (std::size_t i = 0; i < static_cast<std::size_t>(whole(mesh, "vdata.totlayer")); ++i)
                if (f.number(*layer, "type", i) == 2) held = f.follow(*layer, "data", i);
        if (!held && has(mesh, "dvert")) held = f.follow(mesh, "dvert");
        fbx::Skin s;
        s.offsets.push_back(0);
        if (held && held->count < points) bad("mesh " + m.name + ": weights are missing");
        for (std::size_t v = 0; v < points; ++v) {
            const int n = held ? static_cast<int>(f.number(*held, "totweight", v)) : 0;
            if (n > 0) {
                const Block* w = f.follow(*held, "dw", v);
                if (!w || w->count < static_cast<std::size_t>(n)) bad("mesh " + m.name + ": weights are missing");
                const std::string_view bytes = f.content(*w);
                const std::size_t size = bytes.size() / w->count, group_at = f.dna().place(w->structure, "def_nr").offset, weight_at = f.dna().place(w->structure, "weight").offset;
                for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
                    std::uint32_t group;
                    float weight;
                    std::memcpy(&group, bytes.data() + i * size + group_at, 4);
                    std::memcpy(&weight, bytes.data() + i * size + weight_at, 4);
                    if (group < bone_of.size() && bone_of[group] >= 0 && weight > 0) s.weights.push_back({static_cast<std::uint32_t>(bone_of[group]), weight});
                }
            }
            s.offsets.push_back(static_cast<std::uint32_t>(s.weights.size()));
        }
        m.skin = std::move(s);
    }

    // ---- Materials ----

    void slots(const Block& o, const Block& mesh, fbx::Mesh& m) {
        const int n = whole(o, "totcol");
        if (n <= 0) return;
        const std::vector<const Block*> of_object = list(o, "mat", "totcol");
        std::vector<const Block*> of_mesh;
        if (whole(mesh, "totcol") > 0) of_mesh = list(mesh, "mat", "totcol");
        const Block* bits = f.follow(o, "matbits");
        for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
            const bool own = bits && i < f.content(*bits).size() && f.content(*bits)[i];
            const Block* material_block = own ? of_object[i] : i < of_mesh.size() ? of_mesh[i] : nullptr;
            if (!material_block) bad(m.node + " has an empty material slot");
            const auto [at, is_new] = materials_.try_emplace(material_block, static_cast<std::uint32_t>(out.scene.materials.size()));
            if (is_new) out.scene.materials.push_back(material(*material_block));
            if (std::find(m.materials.begin(), m.materials.end(), at->second) != m.materials.end()) bad(m.node + " has one material in two slots");
            m.materials.push_back(at->second);
        }
    }

    std::string picture(const Block& image) {
        PictureFacts p;
        p.name = id(image);
        const std::string stored = f.text(image, "name");
        const Block* packed = has(image, "packedfiles") ? f.follow(image, "packedfiles.first") : nullptr;
        const Block* bytes = packed ? f.follow(*packed, "packedfile") : has(image, "packedfile") ? f.follow(image, "packedfile") : nullptr;
        if (stored.empty() || bytes) {
            note("picture " + p.name + ": it lies inside the .blend, only its name is kept");
            p.given = p.name;
            std::replace(p.given.begin(), p.given.end(), '\\', '/');
            p.given = p.given.substr(p.given.rfind('/') + 1);
            if (bytes)
                if (const Block* data = f.follow(*bytes, "data")) p.packed = std::string(f.content(*data).substr(0, static_cast<std::size_t>(f.number(*bytes, "size"))));
            p.found = !p.packed.empty();
        } else {
            fs::path file = stored.starts_with("//") ? path_.parent_path() / path_of(stored.substr(2)) : path_.parent_path() / path_of(stored);
            file = file.lexically_normal();
            const auto drive = [](const fs::path& x) { return lower(utf8(x.root_name())); };
            if (drive(file) != drive(path_)) {  // named before the project moved to another drive
                std::vector<fs::path> parts(file.begin(), file.end());
                for (fs::path above = path_.parent_path(); above.has_filename(); above = above.parent_path()) {
                    const auto at = std::find(parts.begin(), parts.end(), above.filename());
                    if (at == parts.end()) continue;
                    fs::path here = above;
                    for (auto i = at + 1; i != parts.end(); ++i) here /= *i;
                    if (std::error_code none; fs::is_regular_file(here, none)) {
                        file = here;
                        break;
                    }
                }
            }
            std::error_code none;
            p.found = fs::is_regular_file(file, none);
            if (p.found)
                if (const fs::path real = fs::canonical(file, none); !none) file = real;
            p.file = utf8_forward(file);
            p.given = relative(file);
        }
        for (const PictureFacts& old : out.pictures)
            if (old.name == p.name) return p.given;
        out.pictures.push_back(p);
        return p.given;
    }

    std::string relative(const fs::path& file) {
        const auto same = [](const fs::path& a, const fs::path& b) { return lower(utf8(a)) == lower(utf8(b)); };
        if (!same(file.root_name(), path_.root_name())) {
            note("picture " + utf8_forward(file) + ": on another drive, only its name is kept");
            return utf8(file.filename());
        }
        const fs::path folder = path_.parent_path();
        auto a = file.begin(), b = folder.begin();
        while (a != file.end() && b != folder.end() && same(*a, *b)) ++a, ++b;
        fs::path to;
        for (; b != folder.end(); ++b) to /= "..";
        for (; a != file.end(); ++a) to /= *a;
        return utf8_forward(to);
    }

    fbx::Material material(const Block& block) {
        fbx::Material m;
        m.name = id(block);
        m.two_sided = !(whole(block, "blend_flag") & 4);
        const Block* tree = f.follow(block, "nodetree");
        const std::vector<const Block*> nodes = tree ? f.chain(*tree, "nodes") : std::vector<const Block*>{};
        const auto kind = [&](const Block& n) { return f.text(n, "idname"); };
        const auto principled = std::find_if(nodes.begin(), nodes.end(), [&](const Block* n) { return kind(*n) == "ShaderNodeBsdfPrincipled"; });
        if (principled == nodes.end()) {
            note("material " + m.name + ": no Principled node, only its name is kept");
            return m;
        }
        const Block& shader = **principled;
        struct Link {
            const Block *node, *from, *to;
        };
        std::vector<Link> links;
        for (const Block* l : f.chain(*tree, "links")) links.push_back({f.follow(*l, "fromnode"), f.follow(*l, "fromsock"), f.follow(*l, "tosock")});
        const auto linked = [&](const Block* socket) -> const Link* {
            for (const Link& l : links)
                if (l.to == socket && l.from && l.node) return &l;
            return nullptr;
        };
        const auto input = [&](std::string_view name) -> const Block& {
            for (const Block* s : f.chain(shader, "inputs"))
                if (f.text(*s, "name") == name) return *s;
            bad("material " + m.name + ": its Principled node has no " + std::string(name));
        };
        const auto real = [&](const Block& socket) {
            const Block* value = f.follow(socket, "default_value");
            return value ? f.number(*value, "value") : 0;
        };
        const auto color = [&](const Block& socket) {
            const Block* value = f.follow(socket, "default_value");
            return value ? Double3{f.number(*value, "value", 0, 0), f.number(*value, "value", 0, 1), f.number(*value, "value", 0, 2)} : Double3{};
        };
        std::vector<const Block*> steps;  // the calculating nodes of the last way
        std::vector<std::string> way;     // the sockets it comes through
        const auto source = [&](const Block& start) -> const Block* {
            steps.clear();
            way.clear();
            const Block* socket = &start;
            for (std::size_t n = 0; const Link* l = linked(socket); ++n) {
                if (n > nodes.size()) bad("material " + m.name + ": its nodes run in a circle");
                way.push_back(f.text(*l->from, "name"));
                const std::string k = kind(*l->node);
                if (whole(*l->node, "flag") & 512) bad("material " + m.name + ": a switched off node, which is not read here");
                if (k == "ShaderNodeTexImage") return f.follow(*l->node, "id");
                if (k != "ShaderNodeNormalMap" && k != "ShaderNodeSeparateColor" && k != "ShaderNodeMath") {
                    note("material " + m.name + ": node " + k + " before the Principled node");
                    return nullptr;
                }
                if (k == "ShaderNodeMath") steps.push_back(l->node);
                const auto inputs = f.chain(*l->node, "inputs");
                if (inputs.empty()) return nullptr;
                const auto next = std::find_if(inputs.begin(), inputs.end(), [&](const Block* s) { return linked(s) != nullptr; });
                socket = next == inputs.end() ? inputs[0] : *next;
            }
            return nullptr;
        };
        m.base_color = color(input("Base Color"));
        m.emissive_color = color(input("Emission Color"));
        m.emissive_factor = real(input("Emission Strength"));
        m.roughness = real(input("Roughness"));
        m.metallic = real(input("Metallic"));
        std::set<const Block*> used;
        const std::array<std::pair<std::string*, const char*>, 3> maps{{{&m.base_color_map, "Base Color"}, {&m.emissive_map, "Emission Color"}, {&m.normal_map, "Normal"}}};
        for (const auto& [target, socket] : maps)
            if (const Block* image = source(input(socket))) {
                *target = picture(*image);
                used.insert(image);
            }
        const Block* rough = source(input("Roughness"));
        const std::vector<std::string> way_rough = way;
        const Block* metal = source(input("Metallic"));
        if (rough && rough == metal && way_rough[0] == "Green" && way[0] == "Blue") {
            m.orm_map = picture(*rough);
            used.insert(rough);
        } else if (rough || metal) {
            note("material " + m.name + ": roughness and metallic do not come from G and B of one picture");
        }
        if (const Block* cut = source(input("Alpha"))) {
            std::vector<double> limits;
            for (const Block* s : steps)
                if (const int how = whole(*s, "custom1"); how == 15 || how == 16) {
                    const auto inputs = f.chain(*s, "inputs");
                    if (inputs.size() > 1) limits.push_back(real(*inputs[1]));
                }
            if (!m.base_color_map.empty() && picture(*cut) == m.base_color_map && way.back() == "Alpha" && limits.size() == 1) m.alpha_cutoff = limits[0];
            else note("material " + m.name + ": its alpha is no cut-out by the alpha of the colour");
        }
        for (const Block* n : nodes)
            if (kind(*n) == "ShaderNodeTexImage")
                if (const Block* image = f.follow(*n, "id"); image && !used.contains(image)) note("material " + m.name + ": picture " + id(*image) + " feeds nothing that is kept");
        return m;
    }

    // ---- Actions ----

    // The slot of the first object that the action moves, or the one with the handle.
    Clip action(const Block& a, int wanted = 0) const {
        Clip clip;
        clip.name = id(a);
        if (whole_pointer(a, "curves.first") && (!has(a, "layer_array") || whole(a, "layer_array_num") == 0)) bad("action " + clip.name + " has the form of an old Blender; open and save the file there once");
        int handle = 0;
        const auto slot_list = has(a, "slot_array") ? list(a, "slot_array", "slot_array_num") : std::vector<const Block*>{};
        clip.slots = slot_list.size();
        for (const Block* s : slot_list) {
            const int type = s ? whole(*s, "idtype") : -1, own = s ? whole(*s, "handle") : 0;
            if (!clip.moves_object && (wanted ? own == wanted : type == 0 || type == 16975)) {
                clip.moves_object = true;
                handle = own;
            }
        }
        const auto layer_list = has(a, "layer_array") ? list(a, "layer_array", "layer_array_num") : std::vector<const Block*>{};
        const auto data_list = has(a, "strip_keyframe_data_array") ? list(a, "strip_keyframe_data_array", "strip_keyframe_data_array_num") : std::vector<const Block*>{};
        if (layer_list.size() > 1) clip.unknown = "it has several layers";
        bool any = false;
        for (const Block* l : layer_list) {
            const auto strips = l ? list(*l, "strip_array", "strip_array_num") : std::vector<const Block*>{};
            if (strips.size() > 1) clip.unknown = "it has several strips";
        }
        for (const Block* d : data_list)
            for (const Block* bag : d ? list(*d, "channelbag_array", "channelbag_array_num") : std::vector<const Block*>{})
                for (const Block* c : bag ? list(*bag, "fcurve_array", "fcurve_array_num") : std::vector<const Block*>{}) {
                    if (!c) bad("action " + clip.name + ": a curve is missing");
                    Curve made = curve(*c);
                    for (const Key& k : made.keys) {
                        clip.first = any ? std::min(clip.first, k.t) : k.t;
                        clip.last = any ? std::max(clip.last, k.t) : k.t;
                        any = true;
                    }
                    if (clip.moves_object && whole(*bag, "slot_handle") == handle) clip.curves.push_back(std::move(made));
                }
        if (whole(a, "flag") & 4096) clip.first = f.number(a, "frame_start"), clip.last = f.number(a, "frame_end");
        for (Curve& c : clip.curves)
            if (c.unknown == "cycles") c.unknown = !c.keys.empty() && c.keys.front().t <= clip.first && c.keys.back().t >= clip.last ? "" : "a repeating curve that ends before the clip";
        for (const Block* m : stored(a, "markers")) {
            const int frame = whole(*m, "frame");
            if (frame < 0) bad("action " + clip.name + ": a marker before frame 0");
            clip.markers.push_back({f.text(*m, "name"), static_cast<std::uint32_t>(frame)});
        }
        return clip;
    }

    Curve curve(const Block& c) const {
        Curve out_curve;
        out_curve.path = raw_text(c, "rna_path");
        out_curve.element = whole(c, "array_index");
        out_curve.linear_outside = whole(c, "extend") == 1;
        out_curve.acts = !(whole(c, "flag") & 16);
        const int n = whole(c, "totvert");
        const Block* keys = f.follow(c, "bezt");
        if (n > 0 && !keys) out_curve.unknown = "samples in place of keys";
        if (keys) {
            if (keys->count < static_cast<std::size_t>(std::max(n, 0))) bad("a curve has lost keys");
            for (std::size_t i = 0; i < static_cast<std::size_t>(std::max(n, 0)); ++i) {
                const auto v = [&](std::size_t e) { return f.number(*keys, "vec", i, e); };
                out_curve.keys.push_back({v(3), v(4), v(0), v(1), v(6), v(7), static_cast<int>(f.number(*keys, "ipo", i))});
                if (out_curve.keys.back().how > 2) out_curve.unknown = "an easing (back, bounce, sine ...), which is not computed here";
            }
            if (!std::is_sorted(out_curve.keys.begin(), out_curve.keys.end(), [](const Key& a, const Key& b) { return a.t < b.t; })) out_curve.unknown = "keys that are not in order";
        }
        for (const Block* m : stored(c, "modifiers"))
            if (!(whole(*m, "flag") & 8)) out_curve.unknown = whole(*m, "type") == 4 && out_curve.unknown.empty() ? "cycles" : "a modifier on a curve, which is not computed here";
        return out_curve;
    }
};

}  // namespace

ReadResult read_scene(const File& file, const fs::path& path, const ReadOptions& options) {
    Reader r(file, path);
    r.out.version = std::to_string(file.version() / 100) + "." + std::to_string(file.version() % 100);
    r.out.scene.name = utf8(path.stem());
    r.skeleton();
    r.write_bones();
    r.write_objects(options);
    if (options.clips) r.write_clips(options);
    if (r.out.scene.meshes.empty() && r.out.scene.clips.empty()) bad("no mesh and no clip");
    return std::move(r.out);
}

std::vector<BonePose> pose_at(const File& file, const std::string& action, double frame) {
    Reader r(file, "x.blend");
    r.need_rig();
    const Clip clip = r.action_called(action);
    return r.pose(r.attach(clip, false), frame);
}

fbx::Mat4 rig_at(const File& file, const std::string& action, double frame) {
    Reader r(file, "x.blend");
    r.need_rig();
    const Clip clip = r.action_called(action);
    return r.rig_world(r.attach(clip, false), frame);
}

std::array<double, 2> action_range(const File& file, const std::string& action) {
    const Clip clip = Reader(file, "x.blend").action_called(action);
    return {clip.first, clip.last};
}

}  // namespace uzasset::blend
