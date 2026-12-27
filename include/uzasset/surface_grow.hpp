// A mesh that gets more surface: subdivided after Catmull and Clark, or made a shell with a thickness.
#pragma once

#include "uzasset/fbx_scene.hpp"

#include <cstddef>

namespace uzasset {

struct SubdivideOptions {
    int levels{1};              // each one makes a quad of every corner
    bool on_limit{true};        // the points of the last level go to where endless levels would bring them
    bool border_smooth{true};   // an open border becomes a smooth curve; false: it stays where it is
    bool uv_smooth{true};       // the inside of a UV island is smoothed as the surface is, its border stays straight; false: all straight
};

// The points of the mesh stay the first ones, in their order; the new ones of a level are those of the edges, then those of the
// faces. Every polygon of n corners becomes n quads, in the order of the corners. Weights, colours and real numbers of points go
// over in a straight line, whole numbers by majority; materials, smoothing and numbers of faces are those of the face.
// Throws std::invalid_argument where two borders lie on each other point by point: the surface would tear open there.
void subdivide(fbx::Mesh& mesh, const SubdivideOptions& options);

struct ShellReport {
    std::size_t rim_faces{};      // quads along the open border
    std::size_t folded_faces{};   // faces of a moved side that look the other way than before: the bend is tighter than the thickness
    std::size_t open_edges{};     // edges that do not have two faces afterwards
};

// The surface and its other side, `thickness` metres from each other along the normals, closed along every open border.
// side: 1 = the given surface is the inner side and the new one lies outside, -1 = the other way round, 0 = half and half.
// The outer side comes first (points, then faces, in the order of the mesh), then the inner one, turned, then the rim, which has
// the UV of the border and so no area there.
ShellReport shell(fbx::Mesh& mesh, double thickness, double side);

} // namespace uzasset
