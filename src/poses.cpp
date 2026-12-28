#include "uzasset/poses.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace uzasset::poses {
namespace {

using Json = nlohmann::json;

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument("poses: " + what); }

void only(const Json& object, const std::string& where, std::initializer_list<const char*> keys) {
    if (!object.is_object()) refuse(where + " must be an object");
    for (const auto& item : object.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return item.key() == k; })) refuse(where + ": unknown key " + item.key());
}

struct Block {
    std::string_view bytes;

    template <class T, class From> std::vector<T> as(const char* data, std::size_t count) const {
        std::vector<T> out(count);
        for (std::size_t i = 0; i < count; ++i) {
            From v;
            std::memcpy(&v, data + i * sizeof(From), sizeof(From));
            out[i] = static_cast<T>(v);
        }
        return out;
    }

    // The array `key` of an object, in one of the types that T can hold without loss.
    template <class T> std::vector<T> read(const Json& owner, const char* key, const std::string& where) const {
        const std::string name = where + "." + key;
        if (!owner.contains(key)) refuse(name + " is missing");
        const Json& a = owner.at(key);
        only(a, name, {"type", "offset", "count"});
        const std::string type = a.at("type").get<std::string>();
        const auto offset = a.at("offset").get<std::uint64_t>(), count = a.at("count").get<std::uint64_t>();
        const std::uint64_t width = type == "f64" ? 8 : type == "u8" ? 1 : 4;
        if (offset > bytes.size() || count > (bytes.size() - offset) / width) refuse(name + " runs out of the block");
        const char* data = bytes.data() + offset;
        const auto n = static_cast<std::size_t>(count);
        std::vector<T> out;
        if constexpr (std::is_floating_point_v<T>) {
            if (type == "f32") out = as<T, float>(data, n);
            else if (type == "f64") out = as<T, double>(data, n);
            else refuse(name + " must be f32 or f64");
            if (!std::all_of(out.begin(), out.end(), [](T v) { return std::isfinite(v); })) refuse(name + " has a value that is no number");
        } else if constexpr (std::is_signed_v<T>) {
            if (type != "i32") refuse(name + " must be i32");
            out = as<T, std::int32_t>(data, n);
        } else {
            if (type != "u32") refuse(name + " must be u32");
            out = as<T, std::uint32_t>(data, n);
        }
        return out;
    }
};

std::size_t part_named(const Scene& scene, const Json& name, const std::string& where) {
    if (!name.is_string()) refuse(where + ": a part is given by its name");
    for (std::size_t i = 0; i < scene.parts.size(); ++i)
        if (scene.parts[i].name == name.get<std::string>()) return i;
    refuse(where + ": no part is called " + name.get<std::string>());
}

} // namespace

Scene parse(const std::string& bytes) {
    std::uint64_t length = 0;
    if (bytes.size() < 16 || bytes.compare(0, 8, "UZSOURCE") != 0) refuse("not a .uzsource container");
    std::memcpy(&length, bytes.data() + 8, 8);
    if (length > bytes.size() - 16) refuse("the JSON runs out of the file");
    const Json j = Json::parse(bytes.begin() + 16, bytes.begin() + 16 + static_cast<std::ptrdiff_t>(length));
    const Block block{std::string_view(bytes).substr(16 + static_cast<std::size_t>(length))};
    only(j, "document", {"schema", "units", "name", "points", "triangles", "rest", "parts", "pairs", "samples", "per", "viewers", "directions", "clips"});
    if (j.value("schema", "") != "uzasset.poses/1") refuse("the schema must be uzasset.poses/1");
    if (j.value("units", "") != "metres") refuse("the units must be metres");

    Scene s;
    s.points = j.at("points").get<std::size_t>();
    const auto corners = block.read<std::uint32_t>(j, "triangles", "document");
    if (corners.size() % 3) refuse("triangles must have three corners each");
    for (std::size_t i = 0; i < corners.size(); i += 3) s.triangles.push_back({corners[i], corners[i + 1], corners[i + 2]});
    if (std::any_of(corners.begin(), corners.end(), [&](std::uint32_t c) { return c >= s.points; })) refuse("a triangle names a point that is not there");
    if (j.contains("rest")) {
        s.rest = block.read<float>(j, "rest", "document");
        if (s.rest.size() != s.points * 3) refuse("rest must have three numbers for every point");
    }
    std::set<std::string> names;
    for (const Json& p : j.at("parts")) {
        only(p, "part", {"name", "faces"});
        Part part{p.at("name").get<std::string>(), block.read<std::uint32_t>(p, "faces", "part")};
        if (!names.insert(part.name).second) refuse("two parts are called " + part.name);
        if (part.faces.empty()) refuse("the part " + part.name + " has no faces");
        if (std::any_of(part.faces.begin(), part.faces.end(), [&](std::uint32_t f) { return f >= s.triangles.size(); })) refuse("the part " + part.name + " names a face that is not there");
        s.parts.push_back(std::move(part));
    }
    if (j.contains("pairs")) for (const Json& p : j.at("pairs")) {
        only(p, "pair", {"a", "b", "depth"});
        s.pairs.push_back({part_named(s, p.at("a"), "pair"), part_named(s, p.at("b"), "pair"), p.value("depth", true)});
    }
    s.samples = j.value("samples", std::size_t{0});
    s.per = j.value("per", std::size_t{1});
    if (s.per == 0) refuse("per must be 1 or more");
    if (j.contains("viewers")) for (const Json& v : j.at("viewers")) {
        only(v, "viewer", {"name", "first", "count", "blockers"});
        Viewer viewer{v.at("name").get<std::string>(), v.at("first").get<std::size_t>(), v.at("count").get<std::size_t>(), {}};
        if (viewer.first > s.samples || viewer.count > s.samples - viewer.first) refuse("the viewer " + viewer.name + " has samples that are not there");
        if (viewer.count == 0 || viewer.count % s.per) refuse("the samples of the viewer " + viewer.name + " must be a multiple of per");
        for (const Json& b : v.at("blockers")) viewer.blockers.push_back(part_named(s, b, "viewer " + viewer.name));
        s.viewers.push_back(std::move(viewer));
    }
    if (j.contains("directions")) {
        const auto d = block.read<double>(j, "directions", "document");
        if (d.empty() || d.size() % 3) refuse("directions must have three numbers each");
        for (std::size_t i = 0; i < d.size(); i += 3) s.directions.push_back({d[i], d[i + 1], d[i + 2]});
    }
    for (const Json& c : j.at("clips")) {
        only(c, "clip", {"name", "frames", "positions", "samples", "normals"});
        Clip clip;
        clip.name = c.at("name").get<std::string>();
        const std::string where = "clip " + clip.name;
        clip.frames = block.read<std::int32_t>(c, "frames", where);
        clip.positions = block.read<float>(c, "positions", where);
        if (clip.frames.empty()) refuse(where + " has no frames");
        if (clip.positions.size() != clip.frames.size() * s.points * 3) refuse(where + ": positions must have three numbers for every point of every frame");
        if (s.samples) {
            clip.samples = block.read<double>(c, "samples", where);
            clip.normals = block.read<double>(c, "normals", where);
            if (clip.samples.size() != clip.frames.size() * s.samples * 3 || clip.normals.size() != clip.samples.size()) refuse(where + ": samples and normals must have three numbers for every sample of every frame");
        } else if (c.contains("samples") || c.contains("normals")) {
            refuse(where + ": the document says that there are no samples");
        }
        s.clips.push_back(std::move(clip));
    }
    if (s.clips.empty()) refuse("there is no clip");
    return s;
}

nlohmann::json Writer::add(const char* type, const void* data, std::size_t count, std::size_t width) {
    block_.append((8 - block_.size() % 8) % 8, '\0');
    const std::size_t offset = block_.size();
    if (count) block_.append(static_cast<const char*>(data), count * width);
    return {{"type", type}, {"offset", offset}, {"count", count}};
}

std::string Writer::finish(const nlohmann::json& document) const {
    std::string head = document.dump();
    head.append((8 - head.size() % 8) % 8, ' ');
    const std::uint64_t length = head.size();
    std::string out = "UZSOURCE";
    out.append(reinterpret_cast<const char*>(&length), 8);
    return out + head + block_;
}

void parallel(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& fn) {
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    const auto work = [&] {
        try {
            for (std::size_t i = next++; i < count; i = next++) fn(i);
        } catch (...) {
            if (!failed.exchange(true)) error = std::current_exception();
            next = count;
        }
    };
    std::vector<std::thread> pool;
    for (std::size_t k = 1; k < std::min<std::size_t>(threads, count); ++k) pool.emplace_back(work);
    work();
    for (std::thread& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

} // namespace uzasset::poses
