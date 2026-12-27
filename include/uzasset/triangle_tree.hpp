#pragma once
// A tree of boxes over some triangles of a posed mesh. The shape of the tree is made once; a new pose only moves the boxes (fit), so many frames cost little.
#include "uzasset/geometry.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace uzasset {

class TriangleTree {
public:
    using Triangle = std::array<std::uint32_t, 3>;
    struct Nearest {
        std::size_t triangle = SIZE_MAX;  // row of the triangles given; SIZE_MAX: none within reach
        double distance{};
        Vec3 point{};
        unsigned on{};  // bit k: the corner k carries the point; 7: inside the triangle, two bits: on an edge, one: at a corner
    };
    struct Hit {
        std::size_t triangle = SIZE_MAX;
        double t{};
    };

    // `points`: three numbers for every point; it has to stay alive until the next fit.
    TriangleTree(std::vector<Triangle> triangles, const float* points);
    void fit(const float* points);

    [[nodiscard]] const std::vector<Triangle>& triangles() const { return triangles_; }
    [[nodiscard]] Vec3 corner(std::size_t triangle, int k) const;
    [[nodiscard]] Vec3 low() const;
    [[nodiscard]] Vec3 high() const;

    // Rows of this tree and of the other whose triangles cross or touch, in ascending order. Two that share a point do not count; triangles in one plane neither.
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> crossings(const TriangleTree& other) const;
    // The same inside this tree; the first row is the smaller one.
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> crossings() const;
    [[nodiscard]] Nearest nearest(const Vec3& p, double reach) const;
    // The first triangle on the way, seen from either side.
    [[nodiscard]] Hit first(const Vec3& origin, const Vec3& direction, double reach) const;

private:
    struct Node {
        std::array<float, 3> low, high;
        std::uint32_t first, count;  // count 0: the children are the next node and `first`
    };
    std::uint32_t build(std::uint32_t first, std::uint32_t count, std::vector<std::array<float, 3>>& centres);
    template <class Test> void descend(const TriangleTree& other, std::vector<std::pair<std::uint32_t, std::uint32_t>>& out, const Test& skip) const;

    std::vector<Triangle> triangles_;
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
    const float* points_;
};

} // namespace uzasset
