// Work on surfaces of a source document that an editor did before.
// geometry.picture: a figure in a pose, from a camera with a lens, in clay or painted, on the processor and without a window.
// geometry.lay_on: one surface laid on another, with a region and a limit.
// geometry.cut, geometry.cut_with: a closed mesh in two closed halves.
// geometry.footing: where a figure can stand on a piece.
// geometry.subdivide, geometry.shell: a finer surface, and one with a thickness.
#include "uzasset/cook_preview.hpp"
#include "uzasset/figure_picture.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/source_ops.hpp"
#include "uzasset/surface_cut.hpp"
#include "uzasset/surface_footing.hpp"
#include "uzasset/surface_grow.hpp"
#include "uzasset/surface_lay.hpp"
#include "uzasset/tangent_check.hpp"

#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <set>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
using Ordered = nlohmann::ordered_json;
namespace fs = std::filesystem;
using fbx::Double3;

Json header(const std::string& operation, Json source_files, const Json& options) {
    return {{"operation", operation}, {"source_files", std::move(source_files)}, {"options", options}};
}

// Reading a JSON object: every wrong value is refused with its place, every unknown name too.
struct Reader {
    const Ordered& at;
    std::string place;
    std::set<std::string> known{};

    [[noreturn]] void refuse(const std::string& name, const char* what) const { throw std::invalid_argument(place + (name.empty() ? "" : ": " + name) + " " + what); }
    bool has(const std::string& name) {
        known.insert(name);
        return at.contains(name) && !at.at(name).is_null();
    }
    double number(const std::string& name, double fallback) {
        if (!has(name)) return fallback;
        const Ordered& v = at.at(name);
        if (!v.is_number() || !std::isfinite(v.get<double>())) refuse(name, "must be a number");
        return v.get<double>();
    }
    template <std::size_t N>
    std::array<double, N> numbers(const std::string& name) {
        const Ordered& v = at.at(name);
        if (!v.is_array() || v.size() != N) refuse(name, ("must be " + std::to_string(N) + " numbers").c_str());
        std::array<double, N> out;
        for (std::size_t i = 0; i < N; ++i) {
            if (!v[i].is_number() || !std::isfinite(v[i].get<double>())) refuse(name, ("must be " + std::to_string(N) + " numbers").c_str());
            out[i] = v[i].get<double>();
        }
        return out;
    }
    std::string text(const std::string& name, const std::string& fallback) {
        if (!has(name)) return fallback;
        if (!at.at(name).is_string()) refuse(name, "must be a text");
        return at.at(name).get<std::string>();
    }
    void end() const {
        for (const auto& [name, unused] : at.items())
            if (!known.contains(name)) refuse(name, "is not a known field");
    }
};

Double3 unit(Double3 a, const std::string& place) {
    const double n = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (n < 1e-12) throw std::invalid_argument(place + ": the camera has no direction");
    return {a[0] / n, a[1] / n, a[2] / n};
}
Double3 cross(const Double3& a, const Double3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

void look_along(FigureCamera& c, const Double3& back, const Double3& up) {
    c.back = unit(back, c.name);
    c.right = unit(cross(up, c.back), c.name + " (looks along its own up)");
    c.up = cross(c.back, c.right);
}

void look_from(FigureCamera& c, double azimuth, double elevation, const Double3& target, double distance) {
    const double a = azimuth * std::numbers::pi / 180, e = elevation * std::numbers::pi / 180;
    const Double3 back{std::sin(a) * std::cos(e), -std::cos(a) * std::cos(e), std::sin(e)};
    look_along(c, back, std::abs(elevation) > 89.99 ? Double3{-std::sin(a) * elevation, std::cos(a) * elevation, 0} : Double3{0, 0, 1});
    for (int k = 0; k < 3; ++k) c.eye[k] = target[k] + c.back[k] * distance;
}

FigureCamera read_camera(const std::string& name, const Ordered& v, double reach, std::uint32_t size) {
    FigureCamera c;
    c.name = name;
    c.pixels_x = c.pixels_y = size;
    if (name.empty() || name.find_first_of("/\\:*?\"<>|.") != std::string::npos) throw std::invalid_argument("camera name \"" + name + "\" is no file name");
    if (v.is_array()) {  // a view of geometry.clay
        const Ordered view = {{"azimuth", v.size() > 0 ? v[0] : Ordered()}, {"elevation", v.size() > 1 ? v[1] : Ordered()}, {"target", v.size() > 2 ? v[2] : Ordered()}, {"width", v.size() > 3 ? v[3] : Ordered()}};
        if (v.size() != 4) throw std::invalid_argument("camera " + name + " must be an object or [azimuth, elevation, [x, y, z], width]");
        return read_camera(name, view, reach, size);
    }
    if (!v.is_object()) throw std::invalid_argument("camera " + name + " must be an object or [azimuth, elevation, [x, y, z], width]");
    Reader r{v, "camera " + name};
    c.parallel = r.has("width");
    if (c.parallel && (c.width = r.number("width", 0)) <= 0) r.refuse("width", "must be above 0");
    const bool matrix = r.has("matrix"), eye = r.has("eye"), angles = r.has("azimuth");
    if (matrix + eye + angles != 1) r.refuse("", "needs exactly one of matrix, eye or azimuth");
    const bool target = r.has("target");
    if (matrix) {
        const auto m = r.numbers<16>("matrix");
        if (target) r.refuse("target", "does not go with a matrix");
        c.eye = {m[3], m[7], m[11]};
        look_along(c, {m[2], m[6], m[10]}, {m[1], m[5], m[9]});
        if (c.right[0] * m[0] + c.right[1] * m[4] + c.right[2] * m[8] <= 0) r.refuse("matrix", "is mirrored");
    } else {
        if (!target) r.refuse("target", "is missing");
        const Double3 to = r.numbers<3>("target");
        if (eye) {
            c.eye = r.numbers<3>("eye");
            const Double3 up = r.has("up") ? r.numbers<3>("up") : Double3{0, 0, 1};
            look_along(c, {c.eye[0] - to[0], c.eye[1] - to[1], c.eye[2] - to[2]}, up);
        } else {
            if (!r.has("distance") && !c.parallel) r.refuse("distance", "is missing: a camera with a lens needs it");
            const double distance = r.number("distance", reach);
            if (distance <= 0) r.refuse("distance", "must be above 0");
            look_from(c, r.number("azimuth", 0), r.number("elevation", 0), to, distance);
        }
    }
    c.lens = r.number("lens", 50), c.sensor = r.number("sensor", 36);
    if (c.lens <= 0 || c.sensor <= 0) r.refuse("lens", "and sensor must be above 0");
    const std::string fit = r.text("fit", "auto");
    if (fit != "auto" && fit != "width" && fit != "height") r.refuse("fit", "must be auto, width or height");
    c.fit = fit == "width" ? FigureCamera::Fit::width : fit == "height" ? FigureCamera::Fit::height : FigureCamera::Fit::longer;
    if (r.has("shift")) {
        const auto s = r.numbers<2>("shift");
        c.shift_x = s[0], c.shift_y = s[1];
    }
    if (r.has("size")) {
        const auto s = r.numbers<2>("size");
        for (const double n : s)
            if (n != std::floor(n) || n < 1 || n > 8192) r.refuse("size", "must be two whole numbers from 1 to 8192");
        c.pixels_x = static_cast<std::uint32_t>(s[0]), c.pixels_y = static_cast<std::uint32_t>(s[1]);
    }
    c.near_plane = r.number("near", c.parallel ? -1e9 : .01), c.far_plane = r.number("far", 0);
    if (!c.parallel && c.near_plane <= 0) r.refuse("near", "must be above 0 for a camera with a lens");
    const std::string light = r.text("light", "studio");
    if (light == "rake") c.light = FigureCamera::Light::rake;
    else if (light == "flat") c.light = FigureCamera::Light::flat;
    else if (light == "unlit") c.light = FigureCamera::Light::unlit;
    else if (light != "studio") r.refuse("light", "must be studio, rake, flat or unlit");
    if (r.has("key") && (light == "flat" || light == "unlit")) r.refuse("key", "does not go with a light that has no lamp");
    if (r.has("key")) c.key = unit(r.numbers<3>("key"), "camera " + name + ": key");
    c.pose.clip = r.text("clip", "");
    const double frame = r.number("frame", 0);
    if (frame < 0 || frame != std::floor(frame) || frame > 1e9) r.refuse("frame", "must be a whole number from 0");
    if (frame > 0 && c.pose.clip.empty()) r.refuse("frame", "needs a clip");
    c.pose.frame = static_cast<std::uint32_t>(frame);
    if (r.has("pose")) {
        if (!v.at("pose").is_object()) r.refuse("pose", "must be an object: a bone and its place for each");
        for (const auto& [bone, place] : v.at("pose").items()) {
            if (!place.is_object()) r.refuse("pose", ("of " + bone + " must be an object").c_str());
            Reader b{place, "camera " + name + ": pose of " + bone};
            BonePlace out;
            if (b.has("translation")) out.translation = b.numbers<3>("translation");
            if (b.has("rotation")) {
                auto q = b.numbers<4>("rotation");
                const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
                if (std::abs(n - 1) > .01) b.refuse("rotation", "must be a unit quaternion x, y, z, w");
                for (double& x : q) x /= n;
                out.rotation = q;
            }
            b.end();
            c.pose.bones[bone] = out;
        }
    }
    r.end();
    return c;
}

Result run_picture(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.picture", out);
    Json source_files = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const Ordered file = Ordered::parse(read_source(sources.at("cameras"), "cameras", source_files));
    if (!file.is_object()) throw std::invalid_argument("cameras must be an object: a name and a camera for each");
    const bool whole = file.contains("cameras");
    const Ordered& list = whole ? file.at("cameras") : file;
    if (whole)
        for (const auto& [name, unused] : file.items())
            if (name != "cameras" && name != "hide") throw std::invalid_argument("cameras: " + name + " is not a known field");
    if (!list.is_object() || list.empty() || list.size() > 256) throw std::invalid_argument("from 1 to 256 cameras, each with a name");
    Json hidden = Json::array();
    if (whole && file.contains("hide"))
        for (const Ordered& name : file.at("hide")) {
            const auto before = scene.meshes.size();
            if (!name.is_string()) throw std::invalid_argument("hide must be a list of names of meshes");
            std::erase_if(scene.meshes, [&](const fbx::Mesh& m) { return m.name == name.get<std::string>(); });
            if (scene.meshes.size() == before) throw std::invalid_argument("hide: no mesh " + name.get<std::string>());
            hidden.push_back(name.get<std::string>());
        }
    if (scene.meshes.empty()) throw std::invalid_argument("every mesh is hidden");

    double reach = 1;
    for (const fbx::Mesh& m : scene.meshes)
        for (const Double3& q : m.positions) reach = std::max({reach, std::abs(q[0]) * 4, std::abs(q[1]) * 4, std::abs(q[2]) * 4});
    std::vector<FigureCamera> cameras;
    for (const auto& [name, camera] : list.items()) cameras.push_back(read_camera(name, camera, reach, p.at("size").get<std::uint32_t>()));

    FigureOptions options;
    options.painted = p.at("painted").get<bool>();
    options.directx = p.at("directx_normals").get<bool>();
    options.samples = p.at("samples").get<std::uint32_t>();
    options.dome = p.at("dome").get<std::uint32_t>();
    options.threads = p.at("threads").get<unsigned>();
    options.ground.fill(p.at("ground").get<std::uint8_t>());
    const bool cut_out = p.at("cut_out").get<bool>();

    for (const FigureCamera& c : cameras) options.round = options.round || c.light == FigureCamera::Light::flat;

    // Cameras with one pose share the shadows of the soft light.
    std::vector<std::vector<fbx::Mat4>> bones;
    for (const FigureCamera& c : cameras) {
        try {
            bones.push_back(pose_bones(scene, c.pose));
        } catch (const std::invalid_argument& e) {
            throw std::invalid_argument("camera " + c.name + ": " + e.what());
        }
    }
    std::vector<FigureImage> pictures(cameras.size());
    std::vector<bool> done(cameras.size());
    for (std::size_t i = 0; i < cameras.size(); ++i) {
        if (done[i]) continue;
        const FigureScene figure(posed_scene(scene, bones[i]), sources.at("input").parent_path(), options);
        for (std::size_t k = i; k < cameras.size(); ++k)
            if (!done[k] && bones[k] == bones[i]) pictures[k] = figure.draw(cameras[k]), done[k] = true;
    }

    fs::create_directories(out);
    bool pass = true;
    Json rows = Json::array(), files = Json::array();
    std::vector<fs::path> written;
    for (std::size_t i = 0; i < cameras.size(); ++i) {
        const FigureCamera& c = cameras[i];
        FigureImage& image = pictures[i];
        PreviewRgba8Image png{image.width, image.height, std::move(image.rgba)};
        if (cut_out)  // the colour of the figure alone, without the ground that lies under its edge
            for (std::size_t at = 0; at < png.rgba.size(); at += 4)
                if (const int a = png.rgba[at + 3]; a > 0)
                    for (std::size_t k = 0; k < 3; ++k)
                        png.rgba[at + k] = static_cast<std::uint8_t>(std::clamp((png.rgba[at + k] * 255 - options.ground[k] * (255 - a)) / a, 0, 255));
        const auto bytes = encode_preview_png_rgba8(png, cut_out ? 4 : 3);
        const fs::path path = out / fs::path(std::u8string(c.name.begin(), c.name.end()) + u8".png");
        write_file(path, reinterpret_cast<const char*>(bytes.data()), bytes.size());
        written.push_back(path), files.push_back(c.name + ".png");
        pass = pass && image.covered;
        Json row = {{"name", c.name}, {"size", {image.width, image.height}}, {"covered_pixels", image.covered}, {"box", image.box}, {"eye", c.eye}, {"right", c.right}, {"up", c.up}};
        if (c.parallel) row["width_m"] = c.width;
        else row["lens_mm"] = c.lens, row["sensor_mm"] = c.sensor;
        if (!c.pose.clip.empty()) row["clip"] = c.pose.clip, row["frame"] = c.pose.frame;
        rows.push_back(std::move(row));
    }
    Json report = header("geometry.picture", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", scene.name}, {"hidden", std::move(hidden)}, {"cameras", std::move(rows)}};
    report["files"] = std::move(files);
    report["limitations"] = {"Light is worked out from lamps and a soft sky with shadows; nothing is mirrored in anything else and no light goes through a surface. It is a picture to judge form, pose, fit and paint, not the final photograph.",
                             "Maps are read as PNG."};
    return {std::move(report), std::move(written), pass};
}

const fbx::Mesh& named_mesh(const fbx::Scene& scene, const std::string& name, const std::string& role) {
    if (name.empty() && scene.meshes.size() == 1) return scene.meshes.front();
    for (const fbx::Mesh& m : scene.meshes)
        if (m.name == name) return m;
    throw std::invalid_argument(name.empty() ? role + " has more than one mesh: name one" : role + " has no mesh " + name);
}

Result run_lay_on(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.lay_on", out);
    Json source_files = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const fbx::Scene on = read_scene(sources.at("target"), "target", source_files);
    const Ordered file = Ordered::parse(read_source(sources.at("how"), "how", source_files));
    if (!file.is_object()) throw std::invalid_argument("how must be an object");
    Reader r{file, "how"};
    LayOptions o;
    const auto metres = [&](const char* name) {
        const double v = r.number(name, 0);
        if (v < 0) r.refuse(name, "must be 0 or more");
        return v;
    };
    const auto rounds = [&](const char* name, double fallback, double least) {
        const double v = r.number(name, fallback);
        if (v < least || v > 1000 || v != std::floor(v)) r.refuse(name, "must be a whole number up to 1000");
        return static_cast<std::uint32_t>(v);
    };
    const std::string way = r.text("way", "nearest"), side = r.text("side", "on"), name = r.text("mesh", "");
    if (way == "normal") o.way = LayOptions::Way::normal;
    else if (way == "axis") o.way = LayOptions::Way::axis;
    else if (way != "nearest") r.refuse("way", "must be nearest, normal or axis");
    if (side == "outside") o.side = LayOptions::Side::outside;
    else if (side == "above") o.side = LayOptions::Side::above;
    else if (side != "on") r.refuse("side", "must be on, outside or above");
    const std::string normal = r.text("normal", "smooth");
    if (normal != "flat" && normal != "smooth") r.refuse("normal", "must be smooth or flat");
    if (r.has("normal") && side != "above") r.refuse("normal", "belongs to the side above, and only to it");
    o.flat = normal == "flat";
    if (r.has("axis") != (way == "axis")) r.refuse("axis", "belongs to the way axis, and only to it");
    if (way == "axis") o.axis = r.numbers<3>("axis");
    o.distance = metres("distance"), o.limit = metres("limit");
    o.smooth = rounds("smooth", 0, 0), o.settle = rounds("settle", 8, 1);
    if (r.has("back")) {
        if (!file.at("back").is_boolean()) r.refuse("back", "must be true or false");
        o.back = file.at("back").get<bool>();
    }
    const fbx::Mesh& target = named_mesh(on, r.text("target", ""), "target");
    std::optional<Region> region;
    if (r.has("region")) region = parse_region(Json::parse(file.at("region").dump()));
    r.end();
    const std::string which = !name.empty() ? name : region ? region->mesh : name;
    if (region && !region->mesh.empty() && region->mesh != which) r.refuse("region", "names another mesh");
    fbx::Mesh& mesh = scene.meshes[static_cast<std::size_t>(&named_mesh(scene, which, "input") - scene.meshes.data())];
    const JoinedPlaces places = join_places(mesh);
    const std::vector<double> shares = region ? region_shares(mesh, places, *region) : std::vector<double>(places.size(), 1);
    const LayReport done = lay_on(mesh, places, shares, target, o);
    const bool pass = done.in_region && !done.off && !done.turned_faces;
    const auto millimetres = [](std::vector<double> v) {
        for (double& x : v) x *= 1000;
        return v;
    };
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    write_file(out / "laid.uzsource", bytes.data(), bytes.size());
    Json report = header("geometry.lay_on", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"mesh", mesh.name}, {"target", target.name}, {"vertices", mesh.positions.size()}, {"in_region", done.in_region}, {"moved", done.moved}, {"out_of_reach", done.out_of_reach},
                         {"way_mm", spread(millimetres(done.way))}, {"off_mm", done.error.empty() ? Json() : spread(millimetres(done.error))}, {"off", done.off}, {"faces_turned_over", done.turned_faces}};
    report["files"] = {"laid.uzsource"};
    report["limitations"] = {"off_mm is measured where the way says how far from the target a point has to be: the nearest way, or a distance of 0; not for the side `above`.",
                             "Points are laid, not faces: between two points a coarse mesh may still cut through a finer target."};
    return {std::move(report), {out / "laid.uzsource"}, pass};
}

// Every mesh of the source is ground, in the place it has in the document.
Result run_footing(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.footing", out);
    Json source_files = Json::array();
    const fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const Ordered file = Ordered::parse(read_source(sources.at("how"), "how", source_files));
    if (!file.is_object()) throw std::invalid_argument("how must be an object");
    Reader r{file, "how"};
    const auto points = [&](const char* name) {
        std::vector<Double3> all;
        if (!r.has(name)) return all;
        const Ordered& rows = file.at(name);
        if (!rows.is_array()) r.refuse(name, "must be a list of points");
        for (const Ordered& row : rows) {
            if (!row.is_array() || row.size() != 3 || !std::all_of(row.begin(), row.end(), [](const Ordered& x) { return x.is_number() && std::isfinite(x.get<double>()); }))
                r.refuse(name, "must be points of 3 numbers");
            all.push_back({row[0].get<double>(), row[1].get<double>(), row[2].get<double>()});
        }
        return all;
    };
    const auto within = [&](const char* name, double fallback, double most) {
        const double v = r.number(name, fallback);
        if (v < 0 || v > most) r.refuse(name, "is out of its range");
        return v;
    };
    FootingOptions o;
    if (!r.has("near")) r.refuse("near", "is missing");
    o.near = r.numbers<3>("near");
    if (r.has("facing")) o.facing = r.numbers<3>("facing");
    if (r.has("up")) o.up = r.numbers<3>("up");
    o.reach = within("reach", o.reach, 1000), o.swing = within("swing", o.swing, std::numbers::pi), o.steepest = within("steepest", o.steepest, 180), o.sink = within("sink", o.sink, 10);
    const double steps = r.number("steps", o.steps);
    if (steps < 1 || steps > 100 || steps != std::floor(steps)) r.refuse("steps", "must be a whole number from 1 to 100");
    o.steps = static_cast<std::uint32_t>(steps);
    if (!r.has("chance") || !file.at("chance").is_array()) r.refuse("chance", "must be a list of numbers from 0 to 1, four for every try");
    for (const Ordered& x : file.at("chance")) {
        if (!x.is_number() || !(x.get<double>() >= 0 && x.get<double>() <= 1)) r.refuse("chance", "must be a list of numbers from 0 to 1, four for every try");
        o.chance.push_back(x.get<double>());
    }
    const std::vector<Double3> feet = points("feet"), body = points("body");
    r.end();
    std::vector<float> corners;
    std::vector<TriangleTree::Triangle> triangles;
    for (const fbx::Mesh& m : scene.meshes) {
        const IndexedMesh t = triangles_of(m);
        const auto first = static_cast<std::uint32_t>(corners.size() / 3);
        for (const Vec3& v : t.positions)
            for (const double x : {v.x, v.y, v.z}) corners.push_back(static_cast<float>(x));
        for (const auto& f : t.triangles) triangles.push_back({first + f[0], first + f[1], first + f[2]});
    }
    if (triangles.empty()) throw std::invalid_argument("the ground has no face");
    const TriangleTree tree(std::move(triangles), corners.data());
    const std::optional<Footing> found = footing(tree, feet, body, o);
    Json report = header("geometry.footing", std::move(source_files), p), place = {{"schema", "uzasset.footing/1"}, {"stands", found.has_value()}};
    Json summary = {{"stands", found.has_value()}, {"tries", o.chance.size() / 4}, {"feet", feet.size()}, {"body_points", body.size()}};
    if (found) {
        place["place"] = found->place;
        summary.update({{"tries_that_stood", found->stood}, {"chosen", found->chosen}, {"lean_degrees", found->lean}, {"plane_off_mm", found->plane_off * 1000}, {"body_points_inside", found->inside}});
        for (const double h : found->feet) summary["feet_mm"].push_back(h * 1000);
    }
    const std::string text = place.dump(1);
    fs::create_directories(out);
    write_file(out / "place.json", text.data(), text.size());
    report["diagnostics_pass"] = found.has_value(), report["summary"] = std::move(summary), report["files"] = {"place.json"};
    report["limitations"] = {"The best of the tries, not the best place there is: more tries or another chance may find a better one.",
                             "feet_mm is measured along the normal of the ground; a foot over nothing within 0.4 m counts as 400."};
    return {std::move(report), {out / "place.json"}, found.has_value()};
}

// `operation`: geometry.cut by the plane that `how` names, geometry.cut_with by a mesh of the source `tool`.
Result run_cut(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder(operation, out);
    const bool with_mesh = operation == "geometry.cut_with";
    Json source_files = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    std::optional<fbx::Scene> other;
    if (with_mesh) other = read_scene(sources.at("tool"), "tool", source_files);
    const Ordered file = Ordered::parse(read_source(sources.at("how"), "how", source_files));
    if (!file.is_object()) throw std::invalid_argument("how must be an object");
    Reader r{file, "how"};
    const fbx::Mesh& mesh = named_mesh(scene, r.text("mesh", ""), "input");
    CutTool tool;
    if (with_mesh) {
        tool = mesh_tool(named_mesh(*other, r.text("tool", ""), "tool"));
    } else {
        if (!r.has("point")) r.refuse("point", "is missing");
        if (!r.has("normal")) r.refuse("normal", "is missing");
        tool = plane_tool(r.numbers<3>("point"), r.numbers<3>("normal"), mesh);
    }
    const std::string cap = r.text("material", "");
    r.end();
    fbx::Mesh whole = mesh;
    int slot = -1;
    if (!cap.empty()) {
        auto& all = scene.materials;
        std::size_t m = 0;
        while (m < all.size() && all[m].name != cap) ++m;
        if (m == all.size()) all.emplace_back().name = cap;
        if (whole.materials.empty()) r.refuse("material", "needs a mesh with a material");
        std::size_t s = 0;
        while (s < whole.materials.size() && whole.materials[s] != m) ++s;
        if (s == whole.materials.size()) whole.materials.push_back(static_cast<std::uint32_t>(m));
        slot = static_cast<int>(s);
    }
    CutResult cut = cut_closed(whole, tool, slot);
    const EdgeCount before = count_edges(whole);
    const double size = std::max(std::abs(cut.volume), 1e-30), off = std::abs(cut.front.volume + cut.behind.volume - cut.volume) / size;
    const bool both = cut.front.mesh.face_count() && cut.behind.mesh.face_count();
    const bool pass = both && off <= 1e-6 && !cut.front.edges.open && !cut.behind.edges.open;
    Json left_out = Json::array();
    for (const fbx::Mesh& m : scene.meshes) if (&m != &mesh) left_out.push_back(m.name);
    const std::string name = mesh.name;
    fs::create_directories(out);
    Json halves = Json::object();
    std::vector<fs::path> files;
    for (const auto& [side, half] : {std::pair<std::string, CutHalf*>{"front", &cut.front}, {"behind", &cut.behind}}) {
        halves[side] = {{"faces", half->mesh.face_count()}, {"vertices", half->mesh.positions.size()}, {"volume_m3", half->volume}, {"cut_faces", half->cut_faces}, {"cap_faces", half->cap_faces},
                        {"cap_area_m2", half->cap_area}, {"open_edges", half->edges.open}, {"edges_of_more_than_two_faces", half->edges.crowded}};
        if (!half->mesh.face_count()) continue;
        scene.meshes.clear();
        scene.meshes.push_back(std::move(half->mesh));
        const std::string bytes = fbx::serialize_scene(scene);
        files.push_back(out / (side + ".uzsource"));
        write_file(files.back(), bytes.data(), bytes.size());
    }
    Json report = header(operation, std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"mesh", name}, {"volume_m3", cut.volume}, {"volume_off", off}, {"bodies", cut.bodies}, {"bodies_cut", cut.bodies_cut}, {"points_on_the_cut", cut.points},
                         {"tries", cut.tries}, {"tool_moved_mm", cut.moved * 1000}, {"folded_area_m2", cut.folded_area}, {"edges_of_more_than_two_faces", before.crowded}, {"halves", halves}, {"meshes_left_out", left_out}};
    Json names = Json::array();
    for (const fs::path& f : files) names.push_back(f.filename().string());
    report["files"] = std::move(names);
    report["limitations"] = {"Each closed shell of the mesh is cut and closed by itself: where two shells stood in each other, their caps lie on each other.",
                             "A new place is rounded to doubles; a sliver may come out turned over by that much (folded_area_m2). The net stays closed."};
    return {std::move(report), std::move(files), pass};
}

// Every bad corner goes to bad.json; the report names the first ones.
Result run_tangents(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.tangents", out);
    Json source_files = Json::array();
    const fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    Json meshes = Json::array(), all = Json::array();
    std::size_t total = 0;
    for (const fbx::Mesh& m : scene.meshes) {
        const TangentCheck check = check_tangents(m);
        std::array<std::size_t, 3> count{};
        Json first = Json::array();
        std::set<std::uint32_t> faces;
        for (const BadTangent& b : check.bad) {
            static constexpr const char* names[] = {"missing", "mirrored", "normal"};
            const auto kind = static_cast<std::size_t>(b.kind);
            ++count[kind];
            faces.insert(b.face);
            all.push_back({{"mesh", m.name}, {"face", b.face}, {"corner", b.corner}, {"vertex", b.vertex}, {"at", m.positions[b.vertex]}, {"what", names[kind]}});
            if (first.size() < 8) first.push_back(all.back());
        }
        total += check.bad.size();
        meshes.push_back({{"mesh", m.name}, {"faces", m.face_count()}, {"tangents", check.own ? "of the file" : "made here, MikkTSpace"}, {"normals", check.normals_made ? "made here, smooth" : "of the file"},
                          {"bad_faces", faces.size()}, {"missing", count[0]}, {"mirrored", count[1]}, {"normals_off", count[2]}, {"faces_without_uv_area", check.flat_uv}, {"first", first}});
    }
    fs::create_directories(out);
    const std::string text = all.dump(1);
    write_file(out / "bad.json", text.data(), text.size());
    Json report = header("geometry.tangents", std::move(source_files), p);
    report["diagnostics_pass"] = total == 0;
    report["summary"] = {{"bad_corners", total}, {"meshes", meshes}};
    report["files"] = Json::array({"bad.json"});
    report["limitations"] = {"The first UV layer. A tangent that points along another way of the UV, but has length and side, is not found.",
                             "Without tangents and normals in the file both are made here; an engine that makes its own normals from other smoothing can still meet a bad corner."};
    return {std::move(report), {out / "bad.json"}, total == 0};
}

// Extent, area and what a closed mesh holds.
Json measured(const fbx::Mesh& m) {
    Double3 lo = m.positions.at(0), hi = lo;
    for (const Double3& p : m.positions)
        for (std::size_t a = 0; a < 3; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
    double area = 0, volume = 0;
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        const Double3& o = m.positions[m.corners[m.face_offsets[f]]];
        for (std::uint32_t c = m.face_offsets[f] + 1; c + 1 < m.face_offsets[f + 1]; ++c) {
            const Double3 &a = m.positions[m.corners[c]], &b = m.positions[m.corners[c + 1]];
            const Double3 n = cross({a[0] - o[0], a[1] - o[1], a[2] - o[2]}, {b[0] - o[0], b[1] - o[1], b[2] - o[2]});
            area += std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) / 2;
            volume += (n[0] * o[0] + n[1] * o[1] + n[2] * o[2]) / 6;
        }
    }
    return {{"vertices", m.positions.size()}, {"faces", m.face_count()}, {"size_m", {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}}, {"area_m2", area}, {"volume_m3", volume}};
}

// geometry.subdivide and geometry.shell: more surface for one mesh of a document.
Result run_grow(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder(operation, out);
    Json source_files = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const Ordered file = Ordered::parse(read_source(sources.at("how"), "how", source_files));
    if (!file.is_object()) throw std::invalid_argument("how must be an object");
    Reader r{file, "how"};
    fbx::Mesh& mesh = scene.meshes[static_cast<std::size_t>(&named_mesh(scene, r.text("mesh", ""), "input") - scene.meshes.data())];
    Json report = header(operation, std::move(source_files), p);
    Json summary = {{"mesh", mesh.name}, {"before", measured(mesh)}};
    const bool finer = operation == "geometry.subdivide";
    const std::string name = finer ? "finer.uzsource" : "shell.uzsource";
    bool pass = true;
    if (finer) {
        SubdivideOptions o;
        const double levels = r.number("levels", 1);
        if (!(levels >= 1 && levels <= 4) || levels != std::floor(levels)) r.refuse("levels", "must be a whole number from 1 to 4");
        o.levels = static_cast<int>(levels);
        if (r.has("limit")) {
            if (!file.at("limit").is_boolean()) r.refuse("limit", "must be true or false");
            o.on_limit = file.at("limit").get<bool>();
        }
        const std::string border = r.text("border", "smooth"), uv = r.text("uv", "smooth");
        if (border != "smooth" && border != "keep") r.refuse("border", "must be smooth or keep");
        if (uv != "smooth" && uv != "straight") r.refuse("uv", "must be smooth or straight");
        o.border_smooth = border == "smooth", o.uv_smooth = uv == "smooth";
        r.end();
        subdivide(mesh, o);
        report["limitations"] = {"No creases: an edge that has to stay sharp needs edges beside it.", "A point may carry more bones than before: those of the points round it."};
    } else {
        const double thickness = r.number("thickness", 0), side = r.number("side", 1);
        if (!(thickness > 0)) r.refuse("thickness", "must be more than 0, in metres");
        if (!(side >= -1 && side <= 1)) r.refuse("side", "must be from -1 to 1");
        r.end();
        const ShellReport done = shell(mesh, thickness, side);
        summary["rim_faces"] = done.rim_faces, summary["folded_faces"] = done.folded_faces, summary["open_edges"] = done.open_edges;
        pass = !done.open_edges;
        report["limitations"] = {"The thickness is taken along the normals of the points; in a sharp bend the cloth comes out thinner.", "The rim has no area in the UV.",
                                 "folded_faces: the bend is tighter than the thickness; reported, no defect."};
    }
    summary["after"] = measured(mesh);
    if (mesh.skin) {
        std::uint32_t most = 0;
        double low = 1e300, high = 0;
        for (std::size_t v = 0; v + 1 < mesh.skin->offsets.size(); ++v) {
            double sum = 0;
            for (std::uint32_t w = mesh.skin->offsets[v]; w < mesh.skin->offsets[v + 1]; ++w) sum += mesh.skin->weights[w].weight;
            most = std::max(most, mesh.skin->offsets[v + 1] - mesh.skin->offsets[v]), low = std::min(low, sum), high = std::max(high, sum);
        }
        summary["weights"] = {{"most_bones", most}, {"least_sum", low}, {"most_sum", high}};
    }
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    write_file(out / name, bytes.data(), bytes.size());
    report["diagnostics_pass"] = pass, report["summary"] = std::move(summary), report["files"] = {name};
    return {std::move(report), {out / name}, pass};
}

Result run_surface_work(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (operation == "geometry.lay_on") return run_lay_on(p, sources, out);
    if (operation == "geometry.footing") return run_footing(p, sources, out);
    if (operation.starts_with("geometry.cut")) return run_cut(operation, p, sources, out);
    if (operation == "geometry.tangents") return run_tangents(p, sources, out);
    if (operation == "geometry.subdivide" || operation == "geometry.shell") return run_grow(operation, p, sources, out);
    return run_picture(p, sources, out);
}

} // namespace

Family surface_work_family() {
    const std::vector<std::string> notes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    return {{{"geometry.picture", 1, {"input", "cameras"},
              {boolean_parameter("painted", "--painted", "With the maps and colours of the materials; default: plain clay"),
               boolean_parameter("directx_normals", "--directx-normals", "The green of the normal maps runs down; default: up, as OpenGL has it"),
               boolean_parameter("cut_out", "--cut-out", "Transparent round the figure"),
               integer_parameter("size", "--size", 16, 8192, 700, "Pixels of both sides of a picture whose camera names no size"),
               integer_parameter("samples", "--samples", 1, 8, 2, "Rays for each pixel and axis"),
               integer_parameter("dome", "--dome", 0, 128, 48, "Directions of the soft light, each with its own shadow; 0: soft light without shadows"),
               integer_parameter("ground", "--ground", 0, 255, 46, "The grey behind the figure"),
               integer_parameter("threads", "--threads", 1, 64, 4, "Threads; the pictures do not depend on them")},
              notes, true,
              "Pictures of a figure at rest, in a frame of a clip or in a given pose, from cameras with a lens or parallel ones, in clay or painted: one PNG for each camera, on the processor and without a window. "
              "cameras: JSON, for each name a camera (docs/geometry.md) or a view as in geometry.clay; its light is studio, rake (one low lamp), flat (the same from every side) or unlit (the colour alone). A camera that sees nothing is a defect (exit code 2)",
              {"uzsource", "json"}},
             {"geometry.lay_on", 1, {"input", "target", "how"}, {}, notes, true,
              "Lays one mesh on another: to the nearest place, along the normals or along an axis; on it, only out of it or above it, at a distance, as far as a region and a limit let it. "
              "how: JSON (docs/surface-work.md). Points and faces stay the same ones. A point that is not where it was asked to be, a face that turned over and an empty region are defects (exit code 2)",
              {"uzsource", "uzsource", "json"}},
             {"geometry.footing", 1, {"input", "how"}, {}, notes, true,
              "Where a figure can stand on a piece: a place near a point where all its feet find ground and its body stays out of it, leaning with that ground: place.json, a matrix of 3 rows. The pose is not changed. "
              "how: JSON {near, feet, body, facing, up, reach, swing, steepest, sink, steps, chance} (docs/surface-work.md). No place at all is a defect (exit code 2)",
              {"uzsource", "json"}},
             {"geometry.cut", 1, {"input", "how"}, {}, notes, true,
              "Cuts a closed mesh in two by a plane; both halves come out closed, front.uzsource where the normal shows to and behind.uzsource. how: JSON {mesh, point, normal, material of the cap} (docs/surface-work.md). "
              "Faces beside the cut stay as they were, new corners keep UV, colours, normals and weights. An open mesh is refused; an empty half, an open edge and a volume that is not the same are defects (exit code 2)",
              {"uzsource", "json"}},
             {"geometry.cut_with", 1, {"input", "tool", "how"}, {}, notes, true,
              "Cuts a closed mesh by another closed mesh: front.uzsource is what lies outside the tool, behind.uzsource what lies in it, both closed. how: JSON {mesh, tool, material of the cap} (docs/surface-work.md). "
              "Refusals and defects as in geometry.cut",
              {"uzsource", "uzsource", "json"}},
             {"geometry.tangents", 1, {"input"}, {}, notes, true,
              "Tangents checked corner by corner: those of the file, or those that MikkTSpace makes for a mesh without any. A missing one (no length, no number, no side), one of the wrong hand against the UV and a normal "
              "that is not 1 long are defects (exit code 2), listed in bad.json. An FBX comes in through import.fbx, which carries its tangents",
              {"uzsource"}},
             {"geometry.subdivide", 1, {"input", "how"}, {}, notes, true,
              "Makes one mesh finer after Catmull and Clark, 1 to 4 levels, with its points on the limit surface, UV layers, weights, colours, materials and numbers carried: finer.uzsource. "
              "how: JSON {mesh, levels, limit, border: smooth or keep, uv: smooth or straight} (docs/surface-work.md). A mesh whose borders lie on each other point by point is refused",
              {"uzsource", "json"}},
             {"geometry.shell", 1, {"input", "how"}, {}, notes, true,
              "Gives an open surface a thickness: its other side along the normals and a rim along every open border, closed: shell.uzsource. how: JSON {mesh, thickness in metres, side: 1 outwards, -1 inwards, 0 half and half} "
              "(docs/surface-work.md). An edge without two faces afterwards is a defect (exit code 2)",
              {"uzsource", "json"}}},
            &run_surface_work};
}

} // namespace uzasset::ops
