// Edits of a finished mesh in a source document, and the pictures and numbers to judge them by.
// geometry.clay: the form from fixed cameras, drawn on the processor. geometry.compare: the same mesh before and after an edit.
// geometry.smooth: one region evened, all else as it was.
#include "uzasset/clay.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/source_ops.hpp"
#include "uzasset/surface_edit.hpp"

#include <future>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

// {"name": [azimuth, elevation, [x, y, z], width], ...} in the order of the file, alone or under "views". None: the four sides.
std::vector<ClayView> read_views(const std::string& text) {
    using Ordered = nlohmann::ordered_json;
    const Ordered file = Ordered::parse(text);
    const Ordered& views = file.is_object() && file.contains("views") ? file.at("views") : file;
    if (!views.is_object()) throw std::invalid_argument("views must be an object: a name and [azimuth, elevation, [x, y, z], width] for each");
    std::vector<ClayView> out;
    for (const auto& [name, v] : views.items()) {
        const auto number = [](const Ordered& n) { return n.is_number() && std::isfinite(n.get<double>()); };
        if (!v.is_array() || v.size() != 4 || !number(v[0]) || !number(v[1]) || !v[2].is_array() || v[2].size() != 3 || !number(v[2][0]) || !number(v[2][1]) ||
            !number(v[2][2]) || !number(v[3]) || v[3].get<double>() <= 0)
            throw std::invalid_argument("view " + name + " must be [azimuth, elevation, [x, y, z], width], degrees and metres");
        out.push_back({name, v[0].get<double>(), v[1].get<double>(), {v[2][0].get<double>(), v[2][1].get<double>(), v[2][2].get<double>()}, v[3].get<double>()});
    }
    if (out.size() > 64) throw std::invalid_argument("at most 64 views");
    return out;
}

ClayOptions clay_options(const Json& p) {
    ClayOptions o;
    o.size = p.at("size").get<std::uint32_t>();
    o.samples = p.at("samples").get<std::uint32_t>();
    o.grid = p.at("grid").get<double>();
    o.edges = p.at("edges").get<bool>();
    o.backs = p.at("backs").get<bool>();
    return o;
}

std::vector<Parameter> clay_parameters() {
    return {integer_parameter("size", "--size", 32, 4096, 700, "Side of a picture in pixels"),
            integer_parameter("columns", "--columns", 1, 64, 4, "Pictures in a row of the sheet"),
            integer_parameter("samples", "--samples", 1, 4, 2, "Samples per pixel and axis"),
            number_parameter("grid", "--grid", 0.0, 1e6, 0.0, "Metres between the ruler lines, drawn where an axis lies in the picture; 0: none"),
            boolean_parameter("edges", "--edges", "Draw the edges of the polygons"),
            boolean_parameter("backs", "--backs", "A face seen from its back is red")};
}

std::vector<ClayImage> draw_views(const ClayModel& model, const std::vector<ClayView>& views, const ClayOptions& options, const std::string& before_name) {
    std::vector<ClayImage> pictures(views.size());
    for (std::size_t start = 0; start < views.size(); start += 4) {  // four at a time: a picture of 4096 with 4 samples holds much memory
        std::vector<std::future<void>> work;
        for (std::size_t i = start; i < std::min(views.size(), start + 4); ++i)
            work.push_back(std::async(std::launch::async, [&, i] {
                pictures[i] = model.draw(views[i], options);
                const std::uint32_t scale = std::max(1u, options.size / 350);
                clay_label(pictures[i], before_name + views[i].name, 4 * scale, 4 * scale, scale, {240, 240, 240});
            }));
        for (auto& w : work) w.get();
    }
    return pictures;
}

Json view_rows(const std::vector<ClayView>& views, const std::vector<ClayImage>& pictures, std::uint32_t size) {
    Json rows = Json::array();
    for (std::size_t i = 0; i < views.size(); ++i)
        rows.push_back({{"name", views[i].name}, {"view", {views[i].azimuth, views[i].elevation, views[i].at, views[i].width}}, {"mm_per_pixel", views[i].width * 1000 / size},
                        {"covered_pixels", pictures[i].covered}});
    return rows;
}

void write_sheet(const fs::path& path, ClayImage sheet) {
    PreviewRgba8Image image{sheet.width, sheet.height, std::vector<std::uint8_t>(static_cast<std::size_t>(sheet.width) * sheet.height * 4, 255)};
    for (std::size_t i = 0; i < image.rgba.size() / 4; ++i) std::copy_n(sheet.rgb.data() + i * 3, 3, image.rgba.data() + i * 4);
    sheet = {};
    const std::vector<std::uint8_t> png = encode_preview_png_rgba8(image, 3);
    write_file(path, reinterpret_cast<const char*>(png.data()), png.size());
}

Json header(const std::string& operation, Json source_files, Json options) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)},
            {"coordinate_contract", {{"units", "metres"}, {"frame", "z_up, front -Y"}}}, {"options", std::move(options)}};
}

Result run_clay(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.clay", out);
    Json source_files = Json::array();
    const fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    std::vector<ClayView> views = read_views(read_source(sources.at("views"), "views", source_files));
    const ClayModel model(scene);
    if (views.empty()) views = model.sides();
    const ClayOptions options = clay_options(p);
    const std::vector<ClayImage> pictures = draw_views(model, views, options, "");
    std::size_t faces = 0;
    for (const fbx::Mesh& mesh : scene.meshes) faces += mesh.face_count();
    fs::create_directories(out);
    write_sheet(out / "clay.png", clay_sheet(pictures, p.at("columns").get<std::uint32_t>()));
    Json report = header("geometry.clay", std::move(source_files), p);
    const bool pass = std::all_of(pictures.begin(), pictures.end(), [](const ClayImage& i) { return i.covered > 0; });
    report["diagnostics_pass"] = pass;  // a camera that looks past the form is an error of the views
    report["summary"] = {{"name", scene.name}, {"meshes", scene.meshes.size()}, {"faces", faces}, {"views", view_rows(views, pictures, options.size)}};
    report["files"] = {"clay.png"};
    report["limitations"] = {"The form alone: normals come from the faces, by area, not from the document; no material and no map.", "Parallel projection."};
    return {std::move(report), {out / "clay.png"}, pass};
}

std::vector<double> millimetres(std::vector<double> metres) {
    for (double& v : metres) v *= 1000;
    return metres;
}

template <class T, class F> bool same_list(const std::vector<T>& a, const std::vector<T>& b, F&& same) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), same); }

Json unchanged_layers(const fbx::Mesh& a, const fbx::Mesh& b) {
    const bool weights = a.skin.has_value() == b.skin.has_value() &&
                         (!a.skin || (a.skin->offsets == b.skin->offsets && same_list(a.skin->weights, b.skin->weights, [](const fbx::SkinWeight& x, const fbx::SkinWeight& y) { return x.bone == y.bone && x.weight == y.weight; })));
    return {{"uv", same_list(a.uv_layers, b.uv_layers, [](const fbx::UvLayer& x, const fbx::UvLayer& y) { return x.name == y.name && x.values == y.values; })},
            {"weights", weights},
            {"materials", a.materials == b.materials && a.face_materials == b.face_materials},
            {"colors", same_list(a.color_layers, b.color_layers, [](const fbx::ColorLayer& x, const fbx::ColorLayer& y) { return x.name == y.name && x.values == y.values; })},
            {"normals", a.corner_normals == b.corner_normals && a.vertex_normals == b.vertex_normals}};
}

// One mesh before and after: how far every vertex went, inside the region and outside it.
Json compare_mesh(const fbx::Mesh& a, const fbx::Mesh& b, const Region& region, double tolerance, bool layers_may_change, bool& pass) {
    Json row = {{"mesh", a.name}, {"vertices", {a.positions.size(), b.positions.size()}}, {"faces", {a.face_count(), b.face_count()}}};
    const bool polygons = a.positions.size() == b.positions.size() && a.face_offsets == b.face_offsets && a.corners == b.corners;
    row["same_polygons"] = polygons;
    if (!polygons) {
        pass = false;  // no vertex can be followed; the sheet still shows the two
        return row;
    }
    const Json layers = unchanged_layers(a, b);
    row["unchanged"] = layers;
    const std::vector<double> shares = region_shares(a, join_places(a), region);
    struct Side {
        std::size_t vertices{}, moved{}, worst{};
        double most{}, sum{};
        std::vector<double> ways;
    } in, out;
    for (std::size_t v = 0; v < a.positions.size(); ++v) {
        const fbx::Double3 &p = a.positions[v], &q = b.positions[v];
        const double way = std::sqrt((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]));
        Side& side = shares[v] > 0 ? in : out;
        ++side.vertices;
        if (way > tolerance) ++side.moved, side.sum += way, side.ways.push_back(way);
        if (way > side.most) side.most = way, side.worst = v;
    }
    for (const auto& [name, side] : {std::pair<const char*, Side&>{"inside", in}, {"outside", out}})
        row[name] = {{"vertices", side.vertices}, {"moved", side.moved}, {"greatest_mm", side.most * 1000}, {"mean_of_moved_mm", side.moved ? Json(side.sum / static_cast<double>(side.moved) * 1000) : Json(nullptr)},
                     {"way_of_moved_mm", spread(millimetres(side.ways))}, {"farthest", side.most > 0 ? Json{{"vertex", side.worst}, {"at", a.positions[side.worst]}} : Json(nullptr)}};
    row["faces_turned_over"] = count_turned_faces(a, b);
    row["volume_m3"] = {signed_volume(a), signed_volume(b)};
    pass = pass && out.moved == 0 && (layers_may_change || (layers["uv"] == true && layers["weights"] == true && layers["materials"] == true));
    return row;
}

Result run_compare(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.compare", out);
    Json source_files = Json::array(), meshes = Json::array();
    const fbx::Scene before = read_scene(sources.at("before"), "before", source_files), after = read_scene(sources.at("after"), "after", source_files);
    const Region region = parse_region(Json::parse(read_source(sources.at("region"), "region", source_files)));
    std::vector<ClayView> views = read_views(read_source(sources.at("views"), "views", source_files));
    if (before.meshes.size() != after.meshes.size()) throw std::invalid_argument("the two documents have " + std::to_string(before.meshes.size()) + " and " + std::to_string(after.meshes.size()) + " meshes");
    bool pass = true, found = region.mesh.empty();
    for (std::size_t i = 0; i < before.meshes.size(); ++i) {
        const fbx::Mesh &a = before.meshes[i], &b = after.meshes[i];
        if (a.name != b.name) throw std::invalid_argument("mesh " + std::to_string(i) + " is " + a.name + " before and " + b.name + " after");
        found = found || a.name == region.mesh;
        meshes.push_back(compare_mesh(a, b, region, p.at("tolerance").get<double>(), p.at("layers_may_change").get<bool>(), pass));
    }
    if (!found) throw std::invalid_argument("the document has no mesh " + region.mesh);

    const ClayOptions options = clay_options(p);
    const ClayModel old_form(before), new_form(after);
    if (views.empty()) views = old_form.sides();
    const std::vector<ClayImage> one = draw_views(old_form, views, options, "before "), two = draw_views(new_form, views, options, "after ");
    const auto across = std::min<std::size_t>(p.at("columns").get<std::uint32_t>(), views.size());
    std::vector<ClayImage> sheet;  // a row before, under it the same views after
    for (std::size_t row = 0; row < views.size(); row += across)
        for (const auto* side : {&one, &two})
            for (std::size_t i = row; i < row + across; ++i)
                sheet.push_back(i < views.size() ? (*side)[i] : ClayImage{options.size, options.size, std::vector<std::uint8_t>(static_cast<std::size_t>(options.size) * options.size * 3), 0});
    fs::create_directories(out);
    write_sheet(out / "compare.png", clay_sheet(sheet, static_cast<std::uint32_t>(across)));
    Json report = header("geometry.compare", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", before.name}, {"meshes", std::move(meshes)}, {"views", view_rows(views, one, options.size)}};
    report["files"] = {"compare.png"};
    report["limitations"] = {"Vertices are followed by their number: two meshes with other polygons are shown, not measured, and fail.", "Inside is every vertex to which the region, read on the mesh before, gives a share above 0.",
                             "Whether the new form is good is for the eye."};
    return {std::move(report), {out / "compare.png"}, pass};
}

Result run_smooth(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.smooth", out);
    Json source_files = Json::array(), meshes = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const Region region = parse_region(Json::parse(read_source(sources.at("region"), "region", source_files)));
    SmoothOptions o;
    o.rounds = p.at("rounds").get<std::uint32_t>();
    o.factor = p.at("factor").get<double>();
    o.back = p.at("back").get<double>();
    o.plate = p.at("plate").get<bool>();
    o.along_normal = p.at("along_normal").get<bool>();
    o.limit = p.at("limit").get<double>();
    bool pass = false;
    for (fbx::Mesh& mesh : scene.meshes) {
        if (!region.mesh.empty() && region.mesh != mesh.name) continue;
        const JoinedPlaces places = join_places(mesh);
        const EditReport r = smooth_region(mesh, places, region_shares(mesh, places, region), o);
        pass = pass || r.in_region;
        meshes.push_back({{"mesh", mesh.name}, {"vertices", mesh.positions.size()}, {"in_region", r.in_region}, {"moved", r.moved}, {"way_mm", spread(millimetres(r.way))},
                          {"faces_turned_over", r.turned_faces}, {"volume_m3", {r.volume_before, r.volume_after}}});
    }
    if (meshes.empty()) throw std::invalid_argument("the document has no mesh " + region.mesh);
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    write_file(out / "edited.uzsource", bytes.data(), bytes.size());
    Json report = header("geometry.smooth", std::move(source_files), p);
    report["diagnostics_pass"] = pass;  // a region that holds no point is an error of the region
    report["summary"] = {{"name", scene.name}, {"meshes", std::move(meshes)}};
    report["files"] = {"edited.uzsource"};
    report["limitations"] = {"Vertices outside the region keep their place bit for bit.", "Faces that turn over and the change of volume are measured, not judged; a crossing of the skin with itself is not looked for."};
    return {std::move(report), {out / "edited.uzsource"}, pass};
}

Result run_edit(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (operation == "geometry.smooth") return run_smooth(p, sources, out);
    if (operation == "geometry.compare") return run_compare(p, sources, out);
    return run_clay(p, sources, out);
}

} // namespace

Family surface_edit_family() {
    const std::vector<std::string> notes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    std::vector<Parameter> compare = clay_parameters();
    compare.push_back(number_parameter("tolerance", "--tolerance", 0.0, 1e6, 1e-6, "A vertex that went no farther than this did not move, in metres"));
    compare.push_back(boolean_parameter("layers_may_change", "--layers-may-change", "Other UV, weights or materials are reported and do not fail"));
    return {{{"geometry.clay", 1, {"input", "views"}, clay_parameters(), notes, true,
              "Pictures of the form in plain clay from fixed cameras, on the processor, in one sheet clay.png. views: a JSON object, for each name [azimuth, elevation, [x, y, z], width] in degrees "
              "and metres, azimuth 0 the front (-Y) and 90 the left side (+X); an empty object: the four sides of the whole",
              {"uzsource", "json"}},
             {"geometry.compare", 1, {"before", "after", "region", "views"}, std::move(compare), notes, true,
              "The same mesh before and after an edit: how far its vertices went inside the region, that none outside it moved and that polygons, UV, weights and materials are the same (exit code 2 when not), "
              "and both in clay from the same cameras in compare.png. region: JSON, uzasset.region/1; views: as geometry.clay",
              {"uzsource", "uzsource", "json", "json"}},
             {"geometry.smooth", 1, {"input", "region"},
              {integer_parameter("rounds", "--rounds", 0, 100000, 40, "How often every point goes toward the mean of its neighbours"),
               number_parameter("factor", "--factor", 0.0, 1.0, 0.5, "How much of the way in a round, where the region is full", true),
               number_parameter("back", "--back", 0.0, 1.1, 0.0, "How much of the way back after each round, a little more than the factor, against shrinking; 0: none"),
               boolean_parameter("plate", "--plate", "Instead of rounds: lay the region new as the sheet of least bending that runs on from the skin round it"),
               boolean_parameter("along_normal", "--along-normal", "A point moves only along its normal"),
               number_parameter("limit", "--limit", 0.0, 1e6, 0.0, "The farthest that a point may go, in metres; 0: no limit")},
              notes, true,
              "One region of a mesh made smooth, with a soft edge: the document again as edited.uzsource, with the same polygons, UV and weights, and every point outside the region where it was. "
              "region: JSON, uzasset.region/1",
              {"uzsource", "json"}}},
            &run_edit};
}

} // namespace uzasset::ops
