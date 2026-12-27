// import.blend: a .blend as a source document, without Blender. The reader is in blend_read.cpp; here are the files, the
// check of the written document and the report.
#include "uzasset/assembly.hpp"
#include "uzasset/blend_read.hpp"
#include "uzasset/fbx_read.hpp"
#include "uzasset/operation_families.hpp"

#include <fstream>
#include <set>
#include <stdexcept>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

fs::path utf8_path(const std::string& text) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size())); }

std::string utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the source file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the source file");
    return bytes;
}

bool usable(const std::string& name) {
    bool good = !name.empty() && name != "." && name != "..";
    for (const char c : name) good = good && static_cast<unsigned char>(c) >= 32 && std::string_view("<>:\"/\\|?*").find(c) == std::string_view::npos;
    return good;
}

void write(const fs::path& path, std::string_view bytes) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream) throw std::runtime_error("Cannot write " + utf8(path.filename()));
}

Result run_blend_import(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("import.blend requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path& source = sources.at("input");
    std::string bytes = bytes_of(source);
    Json source_files = Json::array({{{"role", "input"}, {"file", utf8(source.filename())}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}}});
    blend::ReadOptions options;
    options.visible_only = p.value("shown", false);
    options.clips = !p.value("no_clips", false);
    const bool keep_pictures = p.value("pictures", false);
    const blend::ReadResult made = blend::read_scene(blend::File(std::move(bytes)), source, options);
    const fbx::Scene& scene = made.scene;
    if (!usable(scene.name)) throw std::invalid_argument("Not usable as a file name: " + scene.name);

    std::vector<std::string> wrong;
    const std::string document = fbx::serialize_scene(scene);
    const fbx::Difference d = fbx::compare_scenes(scene, fbx::parse_scene(document));
    for (const std::string& w : d.unequal) wrong.push_back("the document: " + w);
    for (const auto& [kind, value] : d.largest)
        if (!(value <= 1e-4)) wrong.push_back("the document: " + kind + " " + std::to_string(value) + " is over the limit");

    Json meshes = Json::array(), clips = Json::array(), objects = Json::array(), sockets = Json::array(), pictures = Json::array(), missing = Json::array(), files = Json::array();
    std::size_t vertices = 0, polygons = 0;
    for (const fbx::Mesh& m : scene.meshes) {
        vertices += m.positions.size();
        polygons += m.face_count();
        Json slots = Json::array(), uv = Json::array(), colors = Json::array();
        for (const auto i : m.materials) slots.push_back(scene.materials[i].name);
        for (const auto& l : m.uv_layers) uv.push_back(l.name);
        for (const auto& l : m.color_layers) colors.push_back(l.name);
        meshes.push_back({{"object", m.node}, {"mesh", m.name}, {"vertices", m.positions.size()}, {"polygons", m.face_count()}, {"materials", slots}, {"uv", uv}, {"colors", colors}, {"weights", m.skin ? m.skin->weights.size() : 0}});
    }
    for (const fbx::Clip& c : scene.clips) clips.push_back({{"name", c.name}, {"fps", c.fps}, {"frames", c.frames}, {"markers", c.markers.size()}});
    for (const blend::ObjectFacts& o : made.objects) {
        Json one = {{"name", o.name}, {"type", o.type}, {"shown", o.shown}, {"rendered", o.rendered}};
        if (!o.parent.empty()) one["parent"] = o.parent;
        if (!o.bone.empty()) one["bone"] = o.bone;
        if (o.world) one["matrix"] = *o.world;
        if (!o.texts.empty()) one["texts"] = o.texts;
        objects.push_back(std::move(one));
    }
    for (const blend::Socket& s : made.sockets) sockets.push_back({{"name", s.name}, {"bone", s.bone}, {"matrix", s.local}});

    fs::create_directories(out);
    std::vector<fs::path> written;
    std::set<std::string> taken;
    const auto put = [&](const fs::path& relative, std::string_view content) {
        write(out / relative, content);
        written.push_back(out / relative);
        files.push_back(utf8(relative));
    };
    if (wrong.empty()) put(utf8_path(scene.name + ".uzsource"), document);
    for (const blend::PictureFacts& pic : made.pictures) {
        Json one = {{"image", pic.name}, {"in_document", pic.given}, {"found", pic.found}, {"inside", !pic.packed.empty()}};
        if (!pic.file.empty()) one["path"] = pic.file;
        if (!pic.found) missing.push_back(pic.file.empty() ? pic.name : pic.file);
        if (keep_pictures && !pic.packed.empty() && wrong.empty()) {
            std::string name = pic.given;
            if (name.find('.') == std::string::npos) name += pic.packed.starts_with("\x89PNG") ? ".png" : pic.packed.starts_with("\xff\xd8") ? ".jpg" : "";
            if (!usable(name) || !taken.insert(name).second) throw std::runtime_error("Two pictures inside the .blend are called " + name + ", or that is no file name");
            fs::create_directories(out / "pictures");
            put(fs::path("pictures") / utf8_path(name), pic.packed);
            one["written"] = "pictures/" + name;
        }
        pictures.push_back(std::move(one));
    }
    Json report = {{"schema_version", 1}, {"operation", "import.blend"}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}};
    report["coordinate_contract"] = {{"units", "metres"}, {"frame", "right-handed Z-up, front toward -Y"}, {"source_unit_metres", made.unit},
                                     {"placement", "meshes in the world: the objects have no place of their own any more"},
                                     {"matrices", "16 numbers by rows, metres; objects to the world, sockets to their bone at rest"}};
    report["options"] = {{"shown", options.visible_only}, {"no_clips", !options.clips}, {"pictures", keep_pictures}};
    report["diagnostics_pass"] = wrong.empty();
    report["summary"] = {{"name", scene.name}, {"blender", made.version}, {"objects", made.objects.size()}, {"meshes", scene.meshes.size()}, {"vertices", vertices}, {"polygons", polygons}, {"materials", scene.materials.size()},
                         {"bones", scene.bones.size()}, {"clips", scene.clips.size()}, {"sockets", made.sockets.size()}, {"pictures", made.pictures.size()}, {"pictures_missing", missing.size()}};
    report["meshes"] = std::move(meshes);
    report["clips"] = std::move(clips);
    report["objects"] = std::move(objects);
    report["sockets"] = std::move(sockets);
    report["pictures"] = std::move(pictures);
    report["missing_pictures"] = std::move(missing);
    report["not_carried"] = made.notes;
    report["mismatches"] = wrong;
    report["document"] = {{"bytes", document.size()}, {"sha256", assembly::sha256_hex(document)}};
    report["files"] = std::move(files);
    report["limitations"] = {
        "Read as the file stores it: modifiers are not applied (each is named under not_carried); curves, hair, lights and cameras are not in the document.",
        "Refused, not guessed: shape keys, constraints, drivers and NLA tracks that move something, two skeletons, mirrored objects, easings other than constant, linear and Bezier, linked libraries, files of the format before Blender 5."};
    return {std::move(report), std::move(written), wrong.empty()};
}

} // namespace

Family blend_import_family() {
    return {{{"import.blend", 1, {"input"},
              {boolean_parameter("shown", "--shown", "Only the meshes that the view layer shows and a render keeps; all of them, if none is"),
               boolean_parameter("no_clips", "--no-clips", "Leave the actions out"),
               boolean_parameter("pictures", "--pictures", "Write the pictures that lie inside the .blend to pictures/")},
              {"import", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
              "A .blend of Blender 5, packed or not, as a uzasset.source/2 document, without Blender: <file>.uzsource with meshes in world space, UVs, normals, "
              "colours, material slots, skeleton, weights and clips; objects, sockets and pictures in the report",
              {"blend"}}},
            &run_blend_import};
}

} // namespace uzasset::ops
