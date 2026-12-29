#include "uzasset/workbench_model.hpp"
#include "uzasset/assembly.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "uzasset/posix.hpp"
#include <unistd.h>
#endif
#define SPNG_STATIC
#include "spng/spng.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

namespace uzasset::workbench {

#ifdef _WIN32
std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return L"(text not valid UTF-8)";
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) throw std::runtime_error("Path is not representable as UTF-8");
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

fs::path executable_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot resolve executable path");
    path.resize(length);
    return path;
}

std::uint64_t ticks() { return GetTickCount64(); }

std::optional<std::wstring> test_value(const wchar_t* variable) {
    wchar_t value[1024]{};
    const DWORD length = GetEnvironmentVariableW(variable, value, 1024);
    if (!length || length >= 1024) return std::nullopt;
    return std::wstring(value, length);
}

#else
// UTF-8 to code points and back; a byte that belongs to none stays visible as U+FFFD.
std::wstring widen(const std::string& text) {
    std::wstring out;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        const int more = lead < 0x80 ? 0 : lead >= 0xC2 && lead < 0xE0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : lead >= 0xF0 && lead < 0xF5 ? 3 : -1;
        std::uint32_t code = more <= 0 ? lead : lead & (0x3F >> more);
        int taken = 0;
        while (taken < more && i + taken < text.size() && (text[i + taken] & 0xC0) == 0x80) code = code << 6 | (text[i + taken++] & 0x3F);
        const bool valid = more >= 0 && taken == more && !(more == 2 && (code < 0x800 || (code >= 0xD800 && code < 0xE000))) &&
                           !(more == 3 && (code < 0x10000 || code > 0x10FFFF));
        if (valid) i += taken;
        out += static_cast<wchar_t>(valid ? code : 0xFFFD);
    }
    return out;
}

std::string narrow(const std::wstring& text) {
    std::string out;
    for (const wchar_t c : text) {
        const auto code = static_cast<std::uint32_t>(c);
        if (code < 0x80) { out += static_cast<char>(code); continue; }
        const int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
        out += static_cast<char>((0xFF00 >> (more + 1) & 0xFF) | code >> 6 * more);
        for (int k = more - 1; k >= 0; --k) out += static_cast<char>(0x80 | (code >> 6 * k & 0x3F));
    }
    return out;
}

fs::path executable_path() { return fs::read_symlink("/proc/self/exe").replace_filename("UzAsset3D"); } // beside the window's own

std::uint64_t ticks() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::optional<std::wstring> test_value(const wchar_t* variable) {
    const char* value = std::getenv(narrow(variable).c_str());
    if (!value || !*value) return std::nullopt;
    return widen(value);
}
#endif

std::wstring number(double value, int decimals) {
    wchar_t buffer[64]{};
    swprintf(buffer, std::size(buffer), L"%.*f", decimals, value);
    return buffer;
}

std::string text_of(const nlohmann::json& value) {
    if (value.is_null()) return "none";
    return value.is_string() ? value.get<std::string>() : value.dump();
}

namespace {
constexpr std::size_t kMaxDetails = 12000; // Characters of job details shown; the report excerpt is cut first.
constexpr std::size_t kMaxTextureImages = 64, kMaxTextureMaterials = 256;
constexpr std::uint32_t kMaxTextureSide = 4096;
constexpr std::uintmax_t kMaxGlbBytes = 1024u << 20; // as the importer

unsigned long process_id() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

// Writes a file that must not exist yet; false when it does, or cannot be created.
bool create_new_file(const fs::path& path, const std::string& body) {
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) && written == body.size();
    CloseHandle(file);
    if (!ok) throw std::runtime_error("cannot write the UV change request");
    return true;
#else
    std::error_code error;
    if (fs::exists(path, error)) return false;
    posix::write_new_file(path, body.data(), body.size(), "UV change request");
    return true;
#endif
}

// Per-user selection record (schema uzasset.workbench-settings/1): %LOCALAPPDATA%\UzAsset3D\workbench-settings.json,
// on Linux ~/.local/state/UzAsset3D/workbench-settings.json or where XDG_STATE_HOME says.
fs::path settings_path() {
#ifdef _WIN32
    wchar_t buffer[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (!length || length >= std::size(buffer)) throw std::runtime_error("LOCALAPPDATA is not set");
    return fs::path(buffer) / L"UzAsset3D" / L"workbench-settings.json";
#else
    const char* state = std::getenv("XDG_STATE_HOME");
    if (state && *state == '/') return fs::path(state) / "UzAsset3D" / "workbench-settings.json";
    const char* home = std::getenv("HOME");
    if (!home || !*home) throw std::runtime_error("HOME is not set");
    return fs::path(home) / ".local/state/UzAsset3D/workbench-settings.json";
#endif
}

std::optional<JobSelection> load_settings() {
    const auto path = settings_path();
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return std::nullopt;
    if (fs::file_size(path, error) > 65536 || error) throw std::runtime_error("Workbench settings file is too large");
    std::ifstream file(path, std::ios::binary);
    const auto json = nlohmann::json::parse(file, nullptr, false);
    if (json.is_discarded() || !json.is_object() || json.value("schema", "") != "uzasset.workbench-settings/1")
        throw std::runtime_error("Workbench settings file is not uzasset.workbench-settings/1");
    const auto& selected = json.at("selected_result");
    if (!selected.is_object()) return std::nullopt;
    JobSelection out;
    out.store = fs::path(widen(selected.at("store").get<std::string>()));
    out.job = selected.at("job").get<std::string>();
    out.output = selected.at("output").get<std::string>();
    out.sha256 = selected.at("sha256").get<std::string>();
    return out;
}

void save_settings(const JobSelection& selection) {
    const auto path = settings_path();
    fs::create_directories(path.parent_path());
    const nlohmann::json json{{"schema", "uzasset.workbench-settings/1"},
                              {"selected_result", {{"store", narrow(selection.store.wstring())}, {"job", selection.job},
                                                   {"output", selection.output}, {"sha256", selection.sha256}}}};
    fs::path temporary = path;
    temporary += L".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << json.dump(2) << '\n';
        if (!file.flush()) throw std::runtime_error("Cannot write the workbench settings");
    }
#ifdef _WIN32
    const bool replaced = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    const bool replaced = posix::move_replace(temporary, path);
#endif
    if (!replaced)
        throw std::runtime_error("Cannot replace the workbench settings");
}

bool is_mesh_output(const std::string& name) {
    const auto dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string extension = name.substr(dot);
    for (auto& c : extension) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return extension == ".glb"; // Self-contained only: a .gltf's external files have no loaded-bytes check here.
}

// Provenance text of one stored job; integrity failures are spelled out, never hidden.
std::wstring job_details(const StoredJob& job) {
    std::string text = "Job " + job.id + "\r\n";
    if (!job.receipt.is_object()) return widen(text + "INTEGRITY FAILURE: receipt rejected: " + job.problem + "\r\n");
    const auto& r = job.receipt;
    const auto state = r.at("state").get<std::string>();
    text += "State: " + state + " (receipt revision " + r.at("revision").dump() + ")\r\n";
    text += "Operation: " + r.at("operation").get<std::string>() + " v" + r.at("operation_version").dump() + "\r\n";
    if (r.contains("event") && r.at("event").is_object()) {
        const auto& e = r.at("event");
        text += "Event: " + text_of(e.value("schema", nlohmann::json())) + " " + text_of(e.value("type", nlohmann::json())) +
                " " + text_of(e.value("from", nlohmann::json())) + " -> " + text_of(e.value("to", nlohmann::json())) +
                " (revision " + text_of(e.value("revision", nlohmann::json())) + ", error " +
                text_of(e.value("error", nlohmann::json())) + ")\r\n";
    } else {
        text += "Event: none recorded\r\n";
    }
    if (r.contains("error")) text += "Error: " + text_of(r.at("error")) + "\r\n";
    const auto& request = r.at("request");
    text += "Sources:\r\n";
    if (request.contains("input"))
        text += "  input " + text_of(request.at("input")) + " sha256 " + text_of(request.at("source_sha256")) + "\r\n";
    if (request.contains("sources") && request.at("sources").is_object())
        for (const auto& [name, source] : request.at("sources").items())
            text += "  " + name + " " + text_of(source.value("input", nlohmann::json())) + " sha256 " +
                    text_of(source.value("source_sha256", nlohmann::json())) + "\r\n";
    if (r.contains("source_trees"))
        for (const auto& [name, tree] : r.at("source_trees").items())
            text += "  " + name + " tree: " + std::to_string(tree.at("files").size()) + " snapshotted files\r\n";
    if (state == "succeeded" && !job.verified) {
        text += "Report: report.json sha256 " + text_of(r.value("report_sha256", nlohmann::json())) + " [" +
                (job.limit.empty() ? std::string("not verified yet") : job.limit) + "]\r\n";
    } else if (state == "succeeded") {
        text += "Report: report.json sha256 " + text_of(r.value("report_sha256", nlohmann::json())) +
                (job.report_ok ? " [verified]" : " [INTEGRITY FAILURE: report.json does not match report_sha256]") + "\r\n";
        text += std::string("Outputs:") + (job.outputs_ok ? " [verified]" : " [INTEGRITY FAILURE: outputs do not match the receipt]") +
                "\r\n";
        if (r.contains("outputs"))
            for (const auto& output : r.at("outputs"))
                text += "  " + text_of(output.value("name", nlohmann::json())) + "  " +
                        text_of(output.value("bytes", nlohmann::json())) + " bytes  sha256 " +
                        text_of(output.value("sha256", nlohmann::json())) + "\r\n";
        if (job.report_ok) { // The exact bytes that hashed to report_sha256; never a second read.
            std::string excerpt;
            for (const char c : job.report_text) {
                if (c == '\n') excerpt += "\r\n";
                else if (c != '\r') excerpt += c;
            }
            const std::size_t room = kMaxDetails > text.size() + 200 ? kMaxDetails - text.size() - 200 : 0;
            if (excerpt.size() > room) excerpt = excerpt.substr(0, room) + "\r\n... (report truncated)";
            text += "Report contents:\r\n" + excerpt + "\r\n";
        }
    }
    return widen(text);
}

// The pixels of a PNG, or why there are none.
Pixels decode_png_image(const std::vector<std::uint8_t>& bytes) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("PNG decoder unavailable");
    int err = spng_set_png_buffer(ctx.get(), bytes.data(), bytes.size());
    spng_ihdr ihdr{};
    if (!err) err = spng_get_ihdr(ctx.get(), &ihdr);
    if (err) throw std::runtime_error(std::string("not a readable PNG: ") + spng_strerror(err));
    if (ihdr.width == 0 || ihdr.height == 0 || ihdr.width > kMaxTextureSide || ihdr.height > kMaxTextureSide)
        throw std::runtime_error("larger than " + std::to_string(kMaxTextureSide) + " pixels per side (" + std::to_string(ihdr.width) + "x" + std::to_string(ihdr.height) + ")");
    Pixels image{ihdr.width, ihdr.height, {}};
    std::size_t decoded = 0;
    if (!err) err = spng_decoded_image_size(ctx.get(), SPNG_FMT_RGBA8, &decoded);
    image.rgba.resize(decoded);
    if (!err) err = spng_decode_image(ctx.get(), image.rgba.data(), decoded, SPNG_FMT_RGBA8, 0);
    if (err || decoded != std::size_t(ihdr.width) * ihdr.height * 4) throw std::runtime_error(std::string("PNG decode failed: ") + (err ? spng_strerror(err) : "size mismatch"));
    return image;
}

// Reads the images and material texture slots of a GLB (embedded buffer views only; a .gltf or an image with a
// `uri` is reported, not read). Never throws: problems become the document's texture_note or an image's error.
void load_glb_textures(Document& document) {
    std::error_code error;
    if (document.path.extension() != L".glb" && document.path.extension() != L".GLB") { document.texture_note = "textures: only GLB-embedded PNG images are shown in the UV view"; return; }
    const auto size = fs::file_size(document.path, error);
    if (error || size > kMaxGlbBytes) { document.texture_note = "textures: file not readable or over 1024 MiB"; return; }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::ifstream file(document.path, std::ios::binary);
    if (!file || (size && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))) { document.texture_note = "textures: GLB not readable"; return; }
    if (bytes.size() < 20 || std::memcmp(bytes.data(), "glTF", 4) != 0) { document.texture_note = "textures: not a GLB container"; return; }
    const auto u32 = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v, bytes.data() + at, 4); return v; };
    const std::uint32_t json_length = u32(12);
    if (u32(16) != 0x4E4F534A || 20ull + json_length > bytes.size()) { document.texture_note = "textures: GLB JSON chunk malformed"; return; }
    try {
        require_bounded_gltf_json(bytes.data() + 20, json_length);
    } catch (const std::exception& failure) { document.texture_note = std::string("textures: ") + failure.what(); return; }
    const auto json = nlohmann::json::parse(bytes.begin() + 20, bytes.begin() + 20 + json_length, nullptr, false);
    if (json.is_discarded() || !json.is_object()) { document.texture_note = "textures: GLB JSON unreadable"; return; }
    std::size_t bin_offset = 0, bin_length = 0;
    const std::size_t bin_header = 20 + json_length;
    if (bin_header + 8 <= bytes.size() && u32(bin_header + 4) == 0x004E4942) {
        bin_length = u32(bin_header);
        bin_offset = bin_header + 8;
        if (bin_offset + bin_length > bytes.size()) { document.texture_note = "textures: GLB BIN chunk malformed"; return; }
    }
    const auto images = json.value("images", nlohmann::json::array()), textures = json.value("textures", nlohmann::json::array()),
               materials = json.value("materials", nlohmann::json::array()), views = json.value("bufferViews", nlohmann::json::array());
    if (!images.is_array() || !textures.is_array() || !materials.is_array() || !views.is_array()) { document.texture_note = "textures: GLB arrays malformed"; return; }
    if (images.empty() || materials.empty()) { document.texture_note = "textures: the GLB has no images or no materials"; return; }
    if (images.size() > kMaxTextureImages || materials.size() > kMaxTextureMaterials) { document.texture_note = "textures: more than 64 images or 256 materials"; return; }
    for (const auto& image : images) {
        TextureImage kept;
        const std::string mime = image.is_object() ? image.value("mimeType", "") : "";
        if (!image.is_object()) kept.error = "image entry malformed";
        else if (image.contains("uri")) kept.error = "external or data URI images are not read";
        else if (!image.contains("bufferView") || !image.at("bufferView").is_number_unsigned()) kept.error = "image without bufferView";
        else {
            const auto view_index = image.at("bufferView").get<std::size_t>();
            if (view_index >= views.size() || !views[view_index].is_object()) kept.error = "image bufferView out of range";
            else {
                const auto& view = views[view_index];
                const auto offset = view.value("byteOffset", std::uint64_t{0}), length = view.value("byteLength", std::uint64_t{0});
                if (view.value("buffer", std::uint64_t{0}) != 0 || !bin_length || offset > bin_length || length > bin_length - offset) kept.error = "image bytes outside the GLB BIN chunk";
                else if (mime != "image/png" && mime != "") kept.error = mime + " is not decoded by the UV view (PNG only)";
                else {
                    const auto* const first = bytes.data() + bin_offset + offset;
                    kept.png.assign(first, first + length);
                    kept.mime = "image/png";
                }
            }
        }
        if (kept.mime.empty()) kept.mime = mime;
        document.images.push_back(std::move(kept));
    }
    const auto image_of = [&](const nlohmann::json& material, const char* group, const char* key) -> std::optional<std::size_t> {
        const nlohmann::json* holder = &material;
        if (group) {
            if (!material.contains(group) || !material.at(group).is_object()) return std::nullopt;
            holder = &material.at(group);
        }
        if (!holder->contains(key) || !holder->at(key).is_object() || !holder->at(key).contains("index")) return std::nullopt;
        const auto& index = holder->at(key).at("index");
        if (!index.is_number_unsigned() || index.get<std::size_t>() >= textures.size()) return std::nullopt;
        const auto& texture = textures[index.get<std::size_t>()];
        if (!texture.is_object() || !texture.contains("source") || !texture.at("source").is_number_unsigned()) return std::nullopt;
        const auto source = texture.at("source").get<std::size_t>();
        return source < document.images.size() ? std::optional<std::size_t>(source) : std::nullopt;
    };
    for (const auto& material : materials) {
        MaterialTextures slots;
        if (material.is_object()) {
            slots.base_color = image_of(material, "pbrMetallicRoughness", "baseColorTexture");
            slots.metallic_roughness = image_of(material, "pbrMetallicRoughness", "metallicRoughnessTexture");
            slots.normal = image_of(material, nullptr, "normalTexture");
            slots.occlusion = image_of(material, nullptr, "occlusionTexture");
            slots.emissive = image_of(material, nullptr, "emissiveTexture");
        }
        document.materials.push_back(slots);
    }
}

std::vector<TextureChannel> texture_channels(const Document& document, std::uint32_t material) {
    std::vector<TextureChannel> out;
    if (material >= document.materials.size()) return out;
    const auto& slots = document.materials[material];
    const auto add = [&](const std::optional<std::size_t>& image, const wchar_t* name, int channel, const char* cook) {
        if (image && *image < document.images.size()) out.push_back({name, *image, channel, cook});
    };
    add(slots.base_color, L"Base colour", 0, "base_color");
    add(slots.normal, L"Normal", 0, "normal");
    add(slots.occlusion, L"Occlusion (R)", 1, "occlusion");
    add(slots.metallic_roughness, L"Roughness (G)", 2, "roughness");
    add(slots.metallic_roughness, L"Metallic (B)", 3, "metallic");
    add(slots.emissive, L"Emissive", 0, "emissive");
    return out;
}

std::unique_ptr<Document> load_document(const fs::path& path) {
    auto document = std::make_unique<Document>();
    document->path = path;
    // Same loader as asset.inspect: UVs in the bottom-left UDIM convention, so the canvas reads like Blender's.
    document->loaded = load_gltf_udim(path);
    document->report = inspect_uv(document->loaded.mesh);
    const auto count = document->loaded.mesh.triangles.size();
    document->overlaps.assign(count, 0);
    for (const auto& pair : document->report.overlaps) {
        if (pair.first < count) ++document->overlaps[pair.first];
        if (pair.second < count) ++document->overlaps[pair.second];
    }
    std::map<std::uint32_t, Document::Domain> domains;
    const auto& faces = document->report.faces;
    for (std::size_t i = 0; i < faces.size(); ++i) {
        auto& domain = domains[faces[i].material_domain];
        domain.id = faces[i].material_domain;
        ++domain.faces;
        const bool overlapped = faces[i].triangle < count && document->overlaps[faces[i].triangle];
        if (faces[i].issues.empty() && !overlapped) continue;
        ++domain.diagnostic;
        document->diagnostic.push_back(i);
    }
    std::sort(document->diagnostic.begin(), document->diagnostic.end(),
              [&](std::size_t a, std::size_t b) { return faces[a].triangle < faces[b].triangle; });
    for (const auto& [id, domain] : domains) document->domains.push_back(domain);
    load_glb_textures(*document);
    // The notices count only when they were read from the bytes the importer hashed.
    auto materials = read_preview_glb_materials(path);
    if (materials.note.empty() && !document->loaded.source_files.empty() && materials.sha256 == document->loaded.source_files.front().sha256) {
        document->material_notices = std::move(materials.notices);
        document->material_notices_omitted = materials.notices_omitted;
    }
    return document;
}

constexpr std::uint64_t kMaxVerifyBytes = 2ull << 30; // Report plus outputs hashed per job selection.


// Text of the comparison the details pane shows; the same numbers the CLI prints.
std::wstring comparison_text(const ImageComparison& c, const fs::path& first, const fs::path& second, const fs::path& difference) {
    std::string text = "Capture comparison (per-pixel RGB, alpha ignored)\r\n";
    text += "First:  " + narrow(first.wstring()) + " sha256 " + c.first_sha256 + "\r\n";
    text += "Second: " + narrow(second.wstring()) + " sha256 " + c.second_sha256 + "\r\n";
    text += "Size: " + std::to_string(c.width) + " x " + std::to_string(c.height) + " (" + std::to_string(c.compared_pixels) + " pixels)\r\n";
    text += "Mismatching pixels: " + std::to_string(c.mismatching_pixels) + " (" + narrow(number(c.mismatch_fraction * 100.0, 4)) + " %)\r\n";
    text += "Maximum absolute difference: " + std::to_string(c.max_abs_difference) + "; mean: " + narrow(number(c.mean_abs_difference, 4)) + "\r\n";
    if (c.box_left >= 0)
        text += "Mismatch box: left " + std::to_string(c.box_left) + ", top " + std::to_string(c.box_top) + ", right " +
                std::to_string(c.box_right) + ", bottom " + std::to_string(c.box_bottom) + "\r\n";
    if (!difference.empty()) text += "Difference image: " + narrow(difference.wstring()) + " sha256 " + c.difference_sha256 + "\r\n";
    return widen(text);
}

// Test hook: when <variable> names a folder, the worker that finished job <id> creates <folder>/<id>.held and
// waits until <folder>/<id>.release exists (bounded to 60 s) before posting its completion.
void test_barrier(const wchar_t* variable, const std::string& id) {
    const auto folder = test_value(variable);
    if (!folder) return;
    const fs::path base(*folder);
    std::error_code error;
    { std::ofstream held(base / (widen(id) + L".held")); }
    for (int i = 0; i < 1200 && !fs::exists(base / (widen(id) + L".release"), error); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

// Submits one request through `service` and waits for its terminal state off the UI thread; a raised cancel flag
// (closing, a newer request) cancels the owned job so no worker outlives the window.
JobResult run_submission(JobService& service, const fs::path& root, std::string operation, nlohmann::json sources,
                         nlohmann::json parameters, std::shared_ptr<std::atomic<bool>> cancel) {
    JobResult result;
    result.kind = JobKind::submit;
    try {
        const ops::Descriptor* descriptor = ops::find(operation);
        if (!descriptor) throw std::invalid_argument("Unknown operation " + operation);
        parameters = ops::normalize_parameters(operation, parameters); // the registry's types, ranges and defaults
        if (cancel->load()) throw std::runtime_error("cancelled before submission");
        nlohmann::json request{{"schema_version", 1}, {"operation", operation}, {"operation_version", descriptor->version},
                               {"timeout_ms", 300000}, {"options", parameters}};
        nlohmann::json named = nlohmann::json::object();
        for (const auto& name : descriptor->sources) {
            if (!sources.contains(name) || !sources.at(name).is_string() || sources.at(name).get<std::string>().empty())
                throw std::invalid_argument("Missing source path: " + name);
            fs::path given(widen(sources.at(name).get<std::string>()));
            if (given.is_relative()) given = root / given; // root-relative, like the service request's input
            const fs::path path = fs::absolute(given).lexically_normal();
            const fs::path relative = path.lexically_relative(fs::absolute(root).lexically_normal());
            if (relative.empty() || *relative.begin() == L"..")
                throw std::invalid_argument("Source " + name + " is outside the service root");
            named[name] = {{"input", narrow(relative.generic_wstring())}, {"source_sha256", assembly::sha256_file(path)}};
        }
        if (descriptor->sources.size() == 1 && descriptor->sources[0] == "input") {
            request["input"] = named["input"]["input"];
            request["source_sha256"] = named["input"]["source_sha256"];
        } else {
            request["sources"] = named;
        }
        request["idempotency_key"] = "workbench-" + std::to_string(ticks()) + "-" + std::to_string(process_id());
        if (cancel->load()) throw std::runtime_error("cancelled before submission");
        const nlohmann::json receipt = service.submit(request);
        result.job_id = receipt.at("id").get<std::string>();
        for (;;) {
            const nlohmann::json state = service.get(result.job_id);
            result.job_state = state.at("state").get<std::string>();
            if (result.job_state == "succeeded" || result.job_state == "failed" || result.job_state == "cancelled") break;
            if (cancel->load() && !result.cancelled) { // the service API is called here, on the worker
                service.cancel(result.job_id);
                result.cancelled = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (result.job_state == "failed")
            result.error = "Job " + result.job_id + " failed: " + service.get(result.job_id).value("error", std::string("unknown"));
    } catch (const std::exception& failure) {
        result.error = failure.what();
    }
    return result;
}

} // namespace

void Model::begin_job(JobKind kind, std::function<JobResult()> work) {
    if (worker_.joinable()) worker_.join();
    job_kind_ = kind;
    busy_ = true;
    next_ = nullptr;
    {
        std::lock_guard lock(shared_->mutex);
        shared_->running = true;
    }
    try {
        worker_ = std::thread([shared = shared_, work = std::move(work)]() noexcept {
            std::unique_ptr<JobResult> result;
            try {
                result = std::make_unique<JobResult>(work());
            } catch (...) {
            }
            std::lock_guard lock(shared->mutex);
            shared->running = false;
            shared->done.notify_all();
            if (shared->closing) return;
            shared->result = std::move(result);
            shared->wake();
        });
    } catch (...) {
        shared_->running = false;
        busy_ = false;
        update_commands();
        throw;
    }
    update_commands();
    update_status();
}

void Model::start_load(const fs::path& requested, std::optional<JobSelection> job) {
    if (busy_) return;
    if (preview_open()) {
        message_ = L"Close the current 3D preview (View > Close 3D Preview) before changing the asset";
        update_status();
        return;
    }
    std::error_code error;
    auto path = fs::absolute(requested, error);
    if (error) path = requested;
    clear_document();
    loaded_job_.reset();
    pending_job_ = std::move(job);
    path_ = path;
    message_ = L"Loading " + path.filename().wstring();
    begin_job(JobKind::load, [path] {
        JobResult result;
        result.kind = JobKind::load;
        try {
            result.document = load_document(path);
        } catch (const std::exception& failure) {
            result.error = failure.what();
        } catch (...) {
            result.error = "Unknown load failure";
        }
        return result;
    });
}

void Model::on_job_done() {
    std::unique_ptr<JobResult> result;
    {
        std::lock_guard lock(shared_->mutex);
        result = std::move(shared_->result);
    }
    if (worker_.joinable()) worker_.join();
    busy_ = false;
    if (!result) {
        if (job_kind_ == JobKind::cook) finish_cook(nullptr);
        message_ = L"Error: background job failed (out of memory?)";
    } else if (result->kind == JobKind::load) {
        finish_load(*result);
    } else if (result->kind == JobKind::cook) {
        finish_cook(result.get());
    } else if (result->kind == JobKind::service) {
        finish_service(*result);
    } else if (result->kind == JobKind::submit) {
        finish_submit(*result);
    } else if (result->kind == JobKind::compare) {
        finish_compare(*result);
    } else if (result->cancelled || result->generation != generation_) {
        message_ = L"Store verification cancelled";
    } else if (result->kind == JobKind::store) {
        finish_store(*result);
    } else {
        finish_verify(*result);
    }
    if (auto next = std::exchange(next_, nullptr); next && !busy_) next();
    update_commands();
    update_status();
}

// Store listing and verification share the one owned worker. A newer request cancels a running one and
// runs after it reports back; load and cook are not cancellable and make the request wait for the user.
bool Model::schedule(std::function<void()> action) {
    ++generation_; // Any completion started before this request is superseded.
    if (!busy_) {
        action();
        return true;
    }
    if (job_kind_ == JobKind::store || job_kind_ == JobKind::verify) {
        cancel_->store(true);
        next_ = std::move(action);
        return true;
    }
    message_ = L"Busy: wait for the current load or preview cook";
    update_status();
    return false;
}

// A writable service is a deliberate choice, separate from read-only browsing. Opening (recovery included) runs on the
// worker; a store another service owns is refused by its lock.
void Model::open_service(const fs::path& root, const fs::path& store) {
    JobConfig config{root, store, executable_};
    service_.reset();
    message_ = L"Opening writable job service on " + store.wstring();
    begin_job(JobKind::service, [config] {
        JobResult result;
        result.kind = JobKind::service;
        result.store = config.store;
        try {
            result.service = std::make_unique<JobService>(config);
        } catch (const std::exception& failure) {
            result.error = failure.what();
        }
        return result;
    });
    service_root_ = root;
    service_store_ = store;
}

void Model::finish_service(JobResult& result) {
    if (!result.error.empty() || !result.service) {
        message_ = L"Error: cannot open the writable job service: " + widen(result.error);
        service_root_.clear();
        service_store_.clear();
        return;
    }
    service_ = std::move(result.service);
    message_ = L"Writable job service: store " + service_store_.wstring() + L", root " + service_root_.wstring();
    open_store(service_store_);
}

// One submission path for the form and the test hook: {operation, sources: {name: path}, parameters}. The
// registry normalizes the parameters (types, ranges, defaults) before any hashing or service work.
void Model::submit_spec(const nlohmann::json& spec) {
    if (!service_ || busy_) throw std::runtime_error("no idle writable job service");
    const std::string operation = spec.at("operation").get<std::string>();
    const nlohmann::json sources = spec.value("sources", nlohmann::json::object());
    const nlohmann::json parameters = spec.value("parameters", nlohmann::json::object());
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    message_ = L"Submitting " + widen(operation);
    JobService* service = service_.get();
    begin_job(JobKind::submit, [service, root = service_root_, operation, sources, parameters, cancel = cancel_] {
        return run_submission(*service, root, operation, sources, parameters, cancel);
    });
}

// The submission worker cancels its job through the service at its next poll.
void Model::cancel_submission() {
    if (!busy_ || job_kind_ != JobKind::submit) return;
    cancel_->store(true);
    message_ = L"Cancelling the submitted job";
    update_status();
}

// Interactive UV edit: the selected source triangle becomes a uzasset.uv-changes/1 request for uv.repair on the
// loaded file (mesh and previous), written as a new file under <service root>/.uzasset-edits (never overwritten)
// and submitted through the same validated path; the repaired result opens through the verified receipt path.
void Model::repair_selected_face() {
    if (!service_) throw std::runtime_error("open a writable job service first");
    if (!document_ || path_.empty()) throw std::runtime_error("load a mesh with UVs first");
    const auto face = selected_face();
    if (!face) throw std::runtime_error("select a UV face to repair");
    const fs::path folder = service_root_ / L".uzasset-edits";
    fs::create_directories(folder);
    fs::path changes;
    for (unsigned attempt = 0; attempt < 100 && changes.empty(); ++attempt) {
        const fs::path candidate = folder / (L"uv-changes-" + std::to_wstring(ticks()) + L"-" +
                                             std::to_wstring(attempt) + L".json");
        const std::string body = nlohmann::json{{"schema", "uzasset.uv-changes/1"}, {"triangles", {*face}}}.dump() + "\n";
        if (!create_new_file(candidate, body)) continue;
        changes = candidate;
    }
    if (changes.empty()) throw std::runtime_error("cannot create a new UV change request file");
    const std::string mesh = narrow(path_.wstring());
    submit_spec({{"operation", "uv.repair"},
                 {"sources", {{"mesh", mesh}, {"previous", mesh}, {"changes", narrow(changes.wstring())}}},
                 {"parameters", nlohmann::json::object()}});
    message_ = L"Repairing UV face " + std::to_wstring(*face);
    update_status();
}

void Model::finish_submit(JobResult& result) {
    if (result.job_id.empty()) { // refused before the service accepted anything
        message_ = L"Error: submission: " + widen(result.error);
        return;
    }
    // Every terminal job is listed from the owned store; a success then opens through the verified path.
    open_after_listing_ = result.job_id;
    open_submitted_ = result.job_state == "succeeded";
    const std::wstring outcome = L"Job " + widen(result.job_id) + L" ended " + widen(result.job_state) +
                                 (result.error.empty() ? L"" : L": " + widen(result.error));
    schedule([this, store = service_store_] { start_store(store, std::nullopt); });
    message_ = outcome;
}

void Model::start_store(const fs::path& folder, std::optional<JobSelection> restore) {
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    message_ = L"Reading job store " + folder.wstring();
    const auto generation = generation_;
    begin_job(JobKind::store, [folder, restore, generation, cancel = cancel_] {
        JobResult result;
        result.kind = JobKind::store;
        result.store = folder;
        result.wanted = restore;
        result.intent = restore ? Intent::restore : Intent::show;
        try {
            result.jobs = browse_job_store(folder);
        } catch (const std::exception& failure) {
            result.error = failure.what();
        }
        result.cancelled = cancel->load();
        result.generation = generation;
        return result;
    });
}

void Model::start_verify(const fs::path& store, const std::string& id, Intent intent, std::optional<JobSelection> wanted) {
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    message_ = L"Verifying job " + widen(id) + L" (report and outputs)";
    unsigned long delay = 0; // Test hook: UZASSET_TEST_VERIFY_DELAY_MS holds verification so its responsiveness is testable.
    if (const auto value = test_value(L"UZASSET_TEST_VERIFY_DELAY_MS")) delay = wcstoul(value->c_str(), nullptr, 10);
    std::uint64_t budget = kMaxVerifyBytes; // Test hook: UZASSET_TEST_VERIFY_BUDGET_BYTES lowers the byte budget.
    if (const auto value = test_value(L"UZASSET_TEST_VERIFY_BUDGET_BYTES")) budget = wcstoull(value->c_str(), nullptr, 10);
    const auto generation = generation_;
    begin_job(JobKind::verify, [store, id, intent, wanted, delay, budget, generation, cancel = cancel_] {
        JobResult result;
        result.kind = JobKind::verify;
        result.store = store;
        result.intent = intent;
        result.wanted = wanted;
        for (unsigned long waited = 0; waited < delay && !cancel->load(); waited += 50)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        try {
            if (cancel->load()) throw std::runtime_error("Verification cancelled");
            result.job = verify_stored_job(store, id, budget, cancel.get());
        } catch (const std::exception& failure) {
            result.error = failure.what();
        }
        result.cancelled = cancel->load();
        result.generation = generation;
        test_barrier(L"UZASSET_TEST_VERIFY_BARRIER", id);
        return result;
    });
    show_details(L"Job " + widen(id) + L"\r\nVerifying report and outputs...");
}

void Model::finish_load(JobResult& result) {
    const auto job = std::exchange(pending_job_, std::nullopt);
    if (!result.error.empty()) {
        message_ = L"Error: cannot load " + path_.filename().wstring() + L": " + widen(result.error);
        return;
    }
    // The loader hashed the bytes it parsed: they must be the bytes the receipt published.
    // Exactly one loaded file: a GLB that pulls external buffers/images is refused, not partly verified.
    if (job && (result.document->loaded.source_files.size() != 1 ||
                result.document->loaded.source_files.front().sha256 != job->sha256)) {
        message_ = L"Error: INTEGRITY FAILURE: output " + widen(job->output) + L" of job " + widen(job->job) +
                   L" changed after its receipt check; not opened";
        return;
    }
    decoded_.reset();
    document_ = std::move(result.document);
    show_document();
    message_ = document_->loaded.limitations.empty() ? std::wstring(L"Loaded")
        : L"Loaded with " + std::to_wstring(document_->loaded.limitations.size()) + L" importer limitations";
    if (job) {
        loaded_job_ = job;
        message_ += L"; job result opened";
        try {
            save_settings(*job);
        } catch (const std::exception& failure) {
            message_ += L"; Error: selection not saved: " + widen(failure.what());
        }
    }
}

// Read-only listing on the worker: receipts validated as the job service validates them; no writer runs.
void Model::open_store(const fs::path& requested, std::optional<JobSelection> restore) {
    std::error_code error;
    auto folder = fs::absolute(requested, error);
    if (error) folder = requested;
    schedule([this, folder, restore] { start_store(folder, restore); });
}

void Model::finish_store(JobResult& result) {
    if (!result.error.empty()) {
        message_ = L"Error: cannot open job store " + result.store.wstring() + L": " + widen(result.error);
        return;
    }
    store_ = result.store;
    jobs_ = std::move(result.jobs);
    show_jobs();
    show_details(L"");
    message_ = L"Job store opened read-only: " + store_.wstring();
    if (!open_after_listing_.empty() && store_ == service_store_) {
        const std::string id = std::exchange(open_after_listing_, {});
        select_job_row(id);
        message_ = L"Job " + widen(id) + L" listed";
        if (std::exchange(open_submitted_, false)) start_verify(store_, id, Intent::open, std::nullopt);
        return;
    }
    if (result.wanted) {
        select_job_row(result.wanted->job);
        const auto index = selected_job_index();
        if (!index || jobs_[*index].id != result.wanted->job) {
            message_ = L"Error: saved job " + widen(result.wanted->job) + L" is no longer in the store; nothing opened";
            return;
        }
        start_verify(store_, result.wanted->job, Intent::restore, result.wanted);
    }
}

// Every selection rereads the receipt and rehashes the report and outputs on the worker.
void Model::show_selected_job() {
    if (const auto index = selected_job_index()) {
        const auto id = jobs_[*index].id;
        schedule([this, id, store = store_] { start_verify(store, id, Intent::show, std::nullopt); });
    }
    update_commands();
    update_status();
}

void Model::open_selected_job() {
    if (preview_open()) {
        message_ = L"Close the current 3D preview before changing the asset";
        update_status();
        return;
    }
    if (const auto index = selected_job_index()) {
        const auto id = jobs_[*index].id;
        schedule([this, id, store = store_] { start_verify(store, id, Intent::open, std::nullopt); });
    }
}

// Opens a succeeded job's GLB only when its receipt, report and outputs passed; a restore also requires the
// exact saved output with the exact saved hash and never substitutes another output.
void Model::finish_verify(JobResult& result) {
    if (!result.error.empty() || !result.job) {
        message_ = L"Error: cannot verify job: " + widen(result.error);
        return;
    }
    const auto& job = *result.job;
    if (result.store == store_)
        for (auto& entry : jobs_)
            if (entry.id == job.id) entry = job;
    show_details(job_details(job));
    const auto id = widen(job.id);
    if (!job.receipt.is_object()) {
        message_ = L"Error: INTEGRITY FAILURE: job " + id + L" receipt rejected: " + widen(job.problem);
        return;
    }
    const auto state = job.receipt.at("state").get<std::string>();
    if (state == "succeeded" && !job.verified) {
        message_ = L"Error: job " + id + L" " + widen(job.limit) + L"; result not opened";
        return;
    }
    const bool broken = state == "succeeded" && (!job.report_ok || !job.outputs_ok);
    if (broken) {
        message_ = L"Error: INTEGRITY FAILURE: job " + id +
                   (!job.report_ok ? L" report.json does not match report_sha256" : L" outputs do not match the receipt") +
                   L"; result not opened";
        return;
    }
    if (result.intent == Intent::show) {
        message_ = L"Job " + id + L" selected; " + (state == "succeeded" ? L"report and outputs verified" : widen(state));
        return;
    }
    if (state != "succeeded") {
        message_ = L"Job " + id + L" is " + widen(state) + L": it has no result to open";
        return;
    }
    const nlohmann::json none = nlohmann::json::array();
    const nlohmann::json* chosen = nullptr;
    for (const auto& output : job.receipt.contains("outputs") ? job.receipt.at("outputs") : none) {
        const auto name = output.at("name").get<std::string>();
        if (result.wanted ? name == result.wanted->output : (!chosen && is_mesh_output(name))) chosen = &output;
    }
    if (result.wanted) {
        if (!chosen) {
            message_ = L"Error: saved output " + widen(result.wanted->output) + L" is no longer in job " + id +
                       L"; nothing opened";
            return;
        }
        if (chosen->at("sha256").get<std::string>() != result.wanted->sha256) {
            message_ = L"Error: saved output " + widen(result.wanted->output) + L" of job " + id +
                       L" has a different SHA-256 than the saved selection; nothing opened";
            return;
        }
        if (!is_mesh_output(result.wanted->output)) {
            message_ = L"Error: saved output " + widen(result.wanted->output) + L" is not a self-contained GLB";
            return;
        }
    }
    if (!chosen) {
        message_ = L"Job " + id + L" has no self-contained GLB output to open (.gltf results are not opened); "
                   L"its report is in the job details";
        return;
    }
    JobSelection selection{result.store, job.id, chosen->at("name").get<std::string>(), chosen->at("sha256").get<std::string>()};
    const auto path = result.store / L"jobs" / fs::path(job.id) / L"outputs" / fs::path(widen(selection.output));
    start_load(path, std::move(selection));
}

void Model::restore_selection() {
    const auto selection = load_settings();
    if (!selection) return;
    std::error_code error;
    if (!fs::is_directory(selection->store, error)) {
        message_ = L"Error: saved job store no longer exists: " + selection->store.wstring();
        update_status();
        return;
    }
    open_store(selection->store, selection);
}

void Model::open_input() {
    std::error_code error;
    if (!input_.empty() && fs::is_directory(input_, error)) guarded([&] { open_store(input_); });
    else if (!input_.empty()) guarded([&] { start_load(input_); });
    else guarded([&] { restore_selection(); });
}

void Model::reload() {
    if (busy_) return;
    if (loaded_job_) {
        const auto selection = *loaded_job_;
        schedule([this, selection] { start_verify(selection.store, selection.job, Intent::restore, selection); });
    } else if (!path_.empty()) {
        start_load(path_);
    }
}

std::wstring Model::row_text(const FaceDiagnostic& face) const {
    std::wstring text = L"#" + std::to_wstring(face.triangle) + L"  M" + std::to_wstring(face.material_domain) + L"  ";
    std::wstring issues;
    for (const auto& issue : face.issues) issues += (issues.empty() ? L"" : L", ") + widen(issue);
    if (face.triangle < document_->overlaps.size() && document_->overlaps[face.triangle])
        issues += (issues.empty() ? L"" : L", ") + std::wstring(L"overlap x") +
                  std::to_wstring(document_->overlaps[face.triangle]);
    text += issues;
    if (face.density_px_cm) text += L"  " + number(*face.density_px_cm, 1) + L" px/cm";
    return text;
}

std::wstring Model::job_row_text(const StoredJob& job) const {
    return job.receipt.is_object()
        ? widen(job.receipt.at("state").get<std::string>() + "  " + job.receipt.at("operation").get<std::string>() + "  " + job.id)
        : L"INVALID RECEIPT  " + widen(job.id);
}

void Model::finish_compare(JobResult& result) {
    if (!result.error.empty()) {
        message_ = L"Error: capture comparison: " + widen(result.error);
        return;
    }
    const auto& c = result.comparison;
    show_details(comparison_text(c, result.first, result.second, result.difference));
    message_ = L"Compared " + result.first.filename().wstring() + L" with " + result.second.filename().wstring() + L": " +
               std::to_wstring(c.mismatching_pixels) + L" of " + std::to_wstring(c.compared_pixels) + L" pixels differ (max " +
               std::to_wstring(c.max_abs_difference) + L")" + (result.difference.empty() ? L"" : L"; difference image published");
}

// CPU comparison of two capture PNGs (phase18 1.4), on the owned worker.
void Model::compare_captures(const fs::path& first, const fs::path& second, const fs::path& difference) {
    message_ = L"Comparing " + first.filename().wstring() + L" with " + second.filename().wstring();
    begin_job(JobKind::compare, [first, second, difference] {
        JobResult result;
        result.kind = JobKind::compare;
        result.first = first;
        result.second = second;
        result.difference = difference;
        try {
            result.comparison = compare_png_files(first, second, difference);
        } catch (const std::exception& failure) {
            result.error = failure.what();
        }
        return result;
    });
}

// The material the texture channels belong to: the chosen domain, or the first domain under "All materials".
std::optional<std::uint32_t> Model::texture_material() const {
    if (!document_) return std::nullopt;
    if (material_) return material_;
    if (document_->domains.empty()) return std::nullopt;
    return document_->domains.front().id;
}

std::wstring Model::status_text(const PreviewStatus& preview) const {
    std::vector<std::wstring> parts;
    if (!message_.empty()) parts.push_back(message_);
    if (busy_) parts.emplace_back(job_kind_ == JobKind::load      ? L"Busy: loading and inspecting"
                                  : job_kind_ == JobKind::cook    ? L"Busy: cooking 3D preview"
                                  : job_kind_ == JobKind::store   ? L"Busy: reading the job store"
                                  : job_kind_ == JobKind::verify  ? L"Busy: verifying the job"
                                  : job_kind_ == JobKind::service ? L"Busy: opening the job service"
                                  : job_kind_ == JobKind::submit  ? L"Busy: running the submitted job"
                                                                  : L"Busy: comparing captures");
    if (document_) {
        const auto& report = document_->report;
        parts.push_back(document_->path.filename().wstring());
        parts.push_back(std::to_wstring(document_->loaded.mesh.triangles.size()) + L" triangles");
        parts.push_back(std::to_wstring(document_->diagnostic.size()) + L" diagnostic faces");
        parts.push_back(std::to_wstring(report.overlaps.size()) + L" overlap pairs" +
                        (report.overlap_complete ? L"" : L" (overlap check incomplete: candidate cap)"));
        if (report.minimum_density_px_cm)
            parts.push_back(L"min density " + number(*report.minimum_density_px_cm, 2) + L" px/cm");
        parts.push_back(matching_ > shown_
            ? L"list truncated: showing " + std::to_wstring(shown_) + L" of " + std::to_wstring(matching_)
            : L"list " + std::to_wstring(shown_) + L" faces");
        if (const auto selected = selected_face())
            parts.push_back(L"selected triangle " + std::to_wstring(*selected) + preview.selection);
        parts.insert(parts.end(), preview.view.begin(), preview.view.end());
        if (!background_.label.empty()) parts.push_back(background_.label);
        else if (!document_->texture_note.empty()) parts.push_back(widen(document_->texture_note));
        if (const auto notices = document_->material_notices.size() + document_->material_notices_omitted)
            parts.push_back(std::to_wstring(notices) + L" material notices: the UV and 3D material views are not full material parity");
    } else if (!busy_ && message_.empty()) {
        parts.emplace_back(L"No asset loaded");
    }
    parts.insert(parts.end(), preview.work.begin(), preview.work.end());
    if (!store_.empty()) parts.push_back(L"store " + std::to_wstring(jobs_.size()) + L" jobs");
    if (loaded_job_)
        parts.push_back(L"result job " + widen(loaded_job_->job) + L" output " + widen(loaded_job_->output) +
                        L" from " + loaded_job_->store.filename().wstring() + L" (hash verified)");
    if (document_ && !document_->loaded.source_files.empty()) {
        const auto& sources = document_->loaded.source_files;
        parts.push_back(L"SHA-256 " + widen(sources.front().sha256) +
                        (sources.size() > 1 ? L" (+" + std::to_wstring(sources.size() - 1) + L" files)"
                                            : std::wstring()));
    }
    std::wstring text;
    for (const auto& part : parts) text += (text.empty() ? L"" : L" | ") + part;
    return text;
}

// The chosen channel becomes the UV view's background: RGB as is, or one channel as grey; an image that could not
// be decoded shows the reason in the status bar and keeps the checker.
bool Model::choose_channel(std::size_t row) {
    background_ = {};
    if (row == 0 || !document_ || row > channels_.size()) return true;
    const auto& channel = channels_[row - 1];
    const auto& image = document_->images[channel.image];
    const auto material = texture_material();
    try {
        if (!image.error.empty()) throw std::runtime_error(image.error);
        if (!decoded_ || decoded_->first != channel.image) {
            decoded_.reset();
            decoded_.emplace(channel.image, decode_png_image(image.png));
        }
    } catch (const std::exception& failure) {
        message_ = L"Error: texture " + channel.name + L" of material " + std::to_wstring(material.value_or(0)) + L": " + widen(failure.what());
        return false;
    }
    const auto& pixels = decoded_->second;
    background_.width = pixels.width;
    background_.height = pixels.height;
    background_.bgra.resize(pixels.rgba.size());
    for (std::size_t i = 0; i < std::size_t(pixels.width) * pixels.height; ++i) {
        const std::uint8_t* p = pixels.rgba.data() + i * 4;
        std::uint8_t* q = background_.bgra.data() + i * 4;
        if (channel.channel == 0) { q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; }
        else { const std::uint8_t value = p[channel.channel - 1]; q[0] = q[1] = q[2] = value; }
        q[3] = 255;
    }
    std::wstring name = channel.name;
    for (auto& c : name) c = static_cast<wchar_t>(towlower(c));
    background_.label = L"texture " + name + L" of material " + std::to_wstring(material.value_or(0)) + L" (" + std::to_wstring(pixels.width) + L"x" + std::to_wstring(pixels.height) + L")";
    message_.clear();
    return true;
}

void Model::list_channels() {
    channels_.clear();
    background_ = {};
    if (const auto material = texture_material()) channels_ = texture_channels(*document_, *material);
}

std::wstring Model::channel_text(const TextureChannel& channel) const {
    return channel.name + L" (material " + std::to_wstring(texture_material().value_or(0)) + L")";
}

std::vector<std::pair<std::wstring, std::optional<std::uint32_t>>> Model::material_rows() const {
    std::vector<std::pair<std::wstring, std::optional<std::uint32_t>>> rows;
    if (!document_) return rows;
    rows.emplace_back(L"All materials (" + std::to_wstring(document_->report.faces.size()) + L" triangles, " +
                          std::to_wstring(document_->diagnostic.size()) + L" diagnostic)", std::nullopt);
    for (const auto& domain : document_->domains)
        rows.emplace_back(L"Material " + std::to_wstring(domain.id) + L" (" + std::to_wstring(domain.faces) + L" triangles, " +
                              std::to_wstring(domain.diagnostic) + L" diagnostic)", domain.id);
    return rows;
}

std::vector<std::size_t> Model::list_faces(std::size_t most) {
    std::vector<std::size_t> rows;
    shown_ = matching_ = 0;
    if (!document_) return rows;
    for (const auto index : document_->diagnostic) {
        if (material_ && document_->report.faces[index].material_domain != *material_) continue;
        ++matching_;
        if (rows.size() < most) rows.push_back(index);
    }
    return rows;
}

std::pair<std::string, std::string> Model::submission_template(const ops::Descriptor& descriptor) const {
    nlohmann::json request{{"sources", nlohmann::json::object()}, {"parameters", nlohmann::json::object()}};
    std::string hint = descriptor.description + "\r\nSources are paths inside the service root " +
                       narrow(service_root_.wstring()) + ".\r\n";
    for (const auto& name : descriptor.sources) request["sources"][name] = "";
    for (const auto& parameter : descriptor.parameters) {
        if (!parameter.default_value.is_null()) request["parameters"][parameter.name] = parameter.default_value;
        hint += parameter.name + ": " + ops::parameters_schema(descriptor).at("properties").at(parameter.name).dump() + "\r\n";
    }
    return {request.dump(2), hint};
}

void Model::stop_jobs() noexcept {
    {
        std::lock_guard lock(shared_->mutex);
        shared_->closing = true;
    }
    cancel_->store(true); // Store verification stops at its next 1 MiB chunk.
}

bool Model::wait_for_jobs(std::chrono::milliseconds limit) noexcept {
    if (!worker_.joinable()) return true;
    {
        std::unique_lock lock(shared_->mutex);
        if (!shared_->done.wait_for(lock, limit, [&] { return !shared_->running; })) return false;
    }
    worker_.join();
    shared_->result.reset();
    return true;
}

void Model::close_service() noexcept {
    if (service_) service_->shutdown(); // Ends its workers; the store lock goes with the service.
    service_.reset();
}

} // namespace uzasset::workbench
