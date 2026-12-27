#pragma once
// One surface laid on another: the points of a mesh go to the surface of a target or to a distance from it, as far as a region lets
// them. Points and faces stay the same ones, and a point outside the region keeps its place bit for bit.
#include "uzasset/indexed_mesh.hpp"
#include "uzasset/surface_edit.hpp"

#include <cstdint>
#include <vector>

namespace uzasset {

struct LayOptions {
    enum class Way { nearest, normal, axis } way{Way::nearest};  // to the nearest place; along the point's own normal; along `axis`
    // on: at the distance, on the side where the point is. outside: only points nearer than the distance, or inside, go out to it.
    // above: over the place of the target, along its normal, by the distance.
    enum class Side { on, outside, above } side{Side::on};
    bool flat{};              // above: along the normal of the face of the target; default: the smooth normal, which shows no steps
    fbx::Double3 axis{};
    bool back{true};          // along a normal or an axis: also backwards, whichever is nearer
    double distance{};        // metres
    double limit{};           // a point that has farther to go keeps its place; 0: no limit
    std::uint32_t smooth{};   // rounds: the net evened over its neighbours, then laid again
    std::uint32_t settle{8};  // a point that comes out too near to another part of the target goes on, at most this often
};
struct LayReport {
    std::size_t in_region{}, moved{};
    std::size_t out_of_reach{};  // nothing of the target within the limit, or in the direction
    std::size_t off{};           // whole share, yet more than 0.05 mm away from the distance that was asked for
    std::vector<double> way;     // metres, of the vertices in the region
    std::vector<double> error;   // metres between the distance to the target and the one asked for, whole shares; empty where the way does not define it
    std::size_t turned_faces{};
};

// The polygons as triangles: a quad is parted across the diagonal that keeps it whole, a larger polygon fan-wise.
IndexedMesh triangles_of(const fbx::Mesh& mesh);

// Throws std::invalid_argument for a target without a face or an axis without a direction.
LayReport lay_on(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<double>& shares, const fbx::Mesh& target, const LayOptions& options);

} // namespace uzasset
