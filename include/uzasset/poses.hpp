#pragma once
// A posed scene ("uzasset.poses/1"): triangles, named parts of them, and the points of every frame of many clips, as the caller has skinned them. The input of
// geometry.crossings and geometry.visible; the container is the one of .uzsource. docs/geometry.md, "Contacts of posed parts".
#include "uzasset/geometry.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace uzasset::poses {

struct Part {
    std::string name;
    std::vector<std::uint32_t> faces;  // rows of Scene::triangles
};

struct Clip {
    std::string name;
    std::vector<std::int32_t> frames;                 // the number each frame has for the caller
    std::vector<float> positions;                     // frames x points x 3
    std::vector<double> samples, normals;             // frames x samples x 3; only for geometry.visible
};

struct Pair {
    std::size_t a{}, b{};  // the same part twice: against itself
    bool depth = true;
};

struct Viewer {
    std::string name;
    std::size_t first{}, count{};         // its samples
    std::vector<std::size_t> blockers;    // parts
};

struct Scene {
    std::size_t points{}, samples{}, per = 1;  // per: how many samples in a row make one result
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<float> rest;  // points x 3, or empty
    std::vector<Part> parts;
    std::vector<Pair> pairs;
    std::vector<Viewer> viewers;
    std::vector<Vec3> directions;  // across, along, up the normal; empty: made by the operation
    std::vector<Clip> clips;
};

// Refuses, by name, what it does not know and everything that points out of its array.
[[nodiscard]] Scene parse(const std::string& bytes);

// An array in the block of a document that is being written.
class Writer {
public:
    nlohmann::json put(const std::vector<std::uint32_t>& v) { return add("u32", v.data(), v.size(), 4); }
    nlohmann::json put(const std::vector<std::int32_t>& v) { return add("i32", v.data(), v.size(), 4); }
    nlohmann::json put(const std::vector<float>& v) { return add("f32", v.data(), v.size(), 4); }
    [[nodiscard]] std::string finish(const nlohmann::json& document) const;

private:
    nlohmann::json add(const char* type, const void* data, std::size_t count, std::size_t width);
    std::string block_;
};

// fn(i) for every i below count on `threads` workers (0: every hardware thread). Every i writes its own place, so the result does not depend on their number.
void parallel(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& fn);

} // namespace uzasset::poses
