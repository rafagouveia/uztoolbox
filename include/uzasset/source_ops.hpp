#pragma once
// What the operations on source documents (.uzsource) share: reading one with its hash, writing one, spreads of numbers.
#include "uzasset/assembly.hpp"
#include "uzasset/fbx_scene.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::ops {

inline std::string utf8_path(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// The bytes of a source; its place, size and hash go to the report.
inline std::string read_source(const std::filesystem::path& path, const char* role, nlohmann::json& source_files) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the source file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the source file");
    source_files.push_back({{"source", role}, {"path", utf8_path(path)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}});
    return bytes;
}

inline fbx::Scene read_scene(const std::filesystem::path& path, const char* role, nlohmann::json& source_files) {
    fbx::Scene scene = fbx::parse_scene(read_source(path, role, source_files));
    if (scene.meshes.empty()) throw std::invalid_argument(std::string(role) + " has no mesh");
    return scene;
}

inline void write_file(const std::filesystem::path& path, const char* bytes, std::size_t size) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes, static_cast<std::streamsize>(size));
    stream.close();
    if (!stream) throw std::runtime_error("Cannot write " + utf8_path(path.filename()));
}

inline void require_new_folder(const std::string& operation, const std::filesystem::path& out) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (std::filesystem::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
}

// Least, greatest and what lies under 5, 50 and 95 % of the values; null for none.
inline nlohmann::json spread(std::vector<double> values) {
    if (values.empty()) return nullptr;
    std::sort(values.begin(), values.end());
    const auto at = [&](double q) { return values[static_cast<std::size_t>(q * static_cast<double>(values.size() - 1) + 0.5)]; };
    return {{"min", values.front()}, {"p05", at(0.05)}, {"p50", at(0.5)}, {"p95", at(0.95)}, {"max", values.back()}};
}

} // namespace uzasset::ops
