// Edits of a finished mesh in a source document, and the pictures and numbers to judge them by.
// geometry.clay: the form from fixed cameras, drawn on the processor.
#include "uzasset/clay.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/source_ops.hpp"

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

Result run_edit(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) { return run_clay(p, sources, out); }

} // namespace

Family surface_edit_family() {
    const std::vector<std::string> notes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    return {{{"geometry.clay", 1, {"input", "views"}, clay_parameters(), notes, true,
              "Pictures of the form in plain clay from fixed cameras, on the processor, in one sheet clay.png. views: a JSON object, for each name [azimuth, elevation, [x, y, z], width] in degrees "
              "and metres, azimuth 0 the front (-Y) and 90 the left side (+X); an empty object: the four sides of the whole",
              {"uzsource", "json"}}},
            &run_edit};
}

} // namespace uzasset::ops
