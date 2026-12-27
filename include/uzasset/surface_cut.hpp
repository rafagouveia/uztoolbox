#pragma once
// A closed mesh cut in two by a plane or by another closed mesh; both halves come out closed. Faces that the cut does not touch stay whole,
// and the corners made on the way take their UV, colours, normals and weights from the face or the edge they lie on.
#include "uzasset/fbx_scene.hpp"
#include "uzasset/inspection.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace uzasset {

// What cuts: a closed surface with its normals outwards. In front is what lies outside it, behind what lies inside.
struct CutTool {
    std::vector<Vec3> points;
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<std::array<fbx::Double2, 3>> uv;  // per triangle; empty: metres along the face
    std::array<fbx::Double3, 3> frame{};          // a plane: its point and two axes, for the UV of the cap
    bool plane{};
};
// `normal` shows to the front. The plane is one face of a tetrahedron far larger than `mesh`.
CutTool plane_tool(const fbx::Double3& point, const fbx::Double3& normal, const fbx::Mesh& mesh);
// Throws std::invalid_argument when the mesh is open or turned inside out.
CutTool mesh_tool(const fbx::Mesh& mesh);

struct EdgeCount {
    std::size_t open{};     // edges, points joined by place, that are not used as often one way as the other: a hole or a face turned over
    std::size_t crowded{};  // closed, but shared by more than two faces
};
EdgeCount count_edges(const fbx::Mesh& mesh);

struct CutHalf {
    fbx::Mesh mesh;
    double volume{};                  // cubic metres, on the triangles the cut was made with
    std::size_t cut_faces{}, cap_faces{};  // new faces on the old surface, and on the surface of the cut
    double cap_area{};
    EdgeCount edges;
};
struct CutResult {
    CutHalf front, behind;
    double volume{};            // of the whole
    std::size_t bodies{}, bodies_cut{}, points{};  // closed shells of the mesh (a hollow belongs to the shell round it); new places on the cut
    std::uint32_t tries{};      // 1: the tool stands exactly where it was asked to be; more: moved by about `moved`
    double moved{};             // metres
    double folded_area{};       // of new triangles that came out turned over, square metres
};

// `cap_slot`: the material slot of the cap in mesh.materials; -1: that of the face beside it.
// Throws std::invalid_argument when the mesh is open, or when mesh or tool cross themselves where the cut goes through.
CutResult cut_closed(const fbx::Mesh& mesh, const CutTool& tool, int cap_slot);

} // namespace uzasset
