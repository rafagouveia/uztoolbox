#pragma once
// Tangents of a mesh, corner by corner: the painter and the engines refuse or misshade a piece for a single bad one.
#include "uzasset/fbx_scene.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace uzasset {

struct BadTangent {
    enum class Kind { missing, mirrored, normal };  // no direction or no side; the side of the other hand; a normal that is not 1 long
    std::uint32_t face{}, corner{}, vertex{};       // corner: its place in the face
    Kind kind{Kind::missing};
};

struct TangentCheck {
    bool own{};               // the mesh brought its tangents; false: made here by MikkTSpace
    bool normals_made{};      // the mesh brought no normals: smooth ones, by the angle at each vertex
    std::size_t flat_uv{};    // faces without area in the UV: they have no side, and only the length is looked at
    std::vector<BadTangent> bad;  // in the order of the faces
};

// Looks at the first UV layer. Throws std::invalid_argument for a mesh without one, and for one without tangents that has a
// polygon of more than four corners.
TangentCheck check_tangents(const fbx::Mesh& mesh);

} // namespace uzasset
