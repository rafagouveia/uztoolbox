#pragma once
// Where a figure can stand: a place near a point where all its feet find ground, leaning with that ground. The pose is never changed.
#include "uzasset/fbx_scene.hpp"
#include "uzasset/triangle_tree.hpp"

#include <optional>
#include <vector>

namespace uzasset {

struct FootingOptions {
    fbx::Double3 near{};
    fbx::Double3 facing{0, -1, 0};  // where the figure's own -Y goes, as far as the ground lets it
    fbx::Double3 up{0, 0, 1};       // away from the surface: a wall is climbed with a level one
    double reach{.5};               // metres to each side of `near`
    double swing{.22};              // radians to each side of `facing`
    double steepest{35};            // degrees between the found ground and `up`
    double sink{.004};              // metres the figure goes into the ground
    std::uint32_t steps{5};         // how often it leans anew
    // From 0 to 1, four for every try: three move the start inside `reach`, one turns it; a start over no ground leaves its fourth to the next try.
    std::vector<double> chance;
};
struct Footing {
    std::array<std::array<double, 4>, 3> place{};  // rows of the matrix: turn and move, of figure points in metres
    std::size_t chosen{}, stood{};                 // the try, and how many tries stood at all
    double plane_off{};                            // metres: the foot that is farthest from the plane through the ground under all
    double lean{};                                 // degrees between the ground and `up`
    std::vector<double> feet;                      // metres over the ground, each foot as it stands; below 0: in it
    std::size_t inside{};                          // points of the body more than 15 mm in the ground
};

// `feet` and `body`: points of the figure in metres, its own ground at z 0. Nothing when no try stands.
// Throws std::invalid_argument for fewer than three feet, no whole try, or a direction without length.
std::optional<Footing> footing(const TriangleTree& ground, const std::vector<fbx::Double3>& feet, const std::vector<fbx::Double3>& body, const FootingOptions& options);

} // namespace uzasset
