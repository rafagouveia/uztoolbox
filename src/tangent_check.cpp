#include "uzasset/tangent_check.hpp"
#include "uzasset/fbx_write.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace uzasset {
namespace {

using fbx::Double3;

double length(double x, double y, double z) { return std::sqrt(x * x + y * y + z * z); }

// The normal of a vertex: those of its faces, each by the angle that the face has there.
std::vector<Double3> normals_by_angle(const fbx::Mesh& m) {
    std::vector<Double3> out(m.positions.size());
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        const std::uint32_t first = m.face_offsets[f], n = m.face_offsets[f + 1] - first;
        const auto at = [&](std::uint32_t i) -> const Double3& { return m.positions[m.corners[first + i % n]]; };
        Double3 normal{};
        for (std::uint32_t i = 0; i < n; ++i)
            for (std::size_t a = 0; a < 3; ++a) {
                const std::size_t b = (a + 1) % 3, c = (a + 2) % 3;
                normal[a] += (at(i)[b] - at(0)[b]) * (at(i + 1)[c] - at(0)[c]) - (at(i)[c] - at(0)[c]) * (at(i + 1)[b] - at(0)[b]);
            }
        const double size = length(normal[0], normal[1], normal[2]);
        if (!(size > 0)) continue;
        for (std::uint32_t i = 0; i < n; ++i) {
            Double3 u, v;
            for (std::size_t a = 0; a < 3; ++a) {
                u[a] = at(i + n - 1)[a] - at(i)[a];
                v[a] = at(i + 1)[a] - at(i)[a];
            }
            const double lengths = length(u[0], u[1], u[2]) * length(v[0], v[1], v[2]);
            if (!(lengths > 0)) continue;
            const double angle = std::acos(std::clamp((u[0] * v[0] + u[1] * v[1] + u[2] * v[2]) / lengths, -1.0, 1.0));
            for (std::size_t a = 0; a < 3; ++a) out[m.corners[first + i]][a] += normal[a] / size * angle;
        }
    }
    for (Double3& n : out)
        if (const double size = length(n[0], n[1], n[2]); size > 0)
            for (double& x : n) x /= size;
    return out;
}

} // namespace

TangentCheck check_tangents(const fbx::Mesh& mesh) {
    if (mesh.uv_layers.empty()) throw std::invalid_argument("Mesh " + mesh.name + " has no UV layer: no tangents");
    TangentCheck out;
    out.own = !mesh.corner_tangents.empty();
    out.normals_made = mesh.corner_normals.empty() && mesh.vertex_normals.empty();
    fbx::Scene scene;
    scene.meshes.push_back(mesh);
    fbx::Mesh& m = scene.meshes.front();
    if (out.normals_made) m.vertex_normals = normals_by_angle(m);
    if (!out.own) fbx::add_tangents(scene);
    const auto& uv = m.uv_layers.front().values;
    for (std::uint32_t f = 0; f < m.face_count(); ++f) {
        const std::uint32_t first = m.face_offsets[f], n = m.face_offsets[f + 1] - first;
        double area = 0, reach = 0;  // twice the area with its sign, and the square of the longest way from the first corner
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto &o = uv[first], &a = uv[first + i], &b = uv[first + (i + 1) % n];
            area += (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
            reach = std::max(reach, (a[0] - o[0]) * (a[0] - o[0]) + (a[1] - o[1]) * (a[1] - o[1]));
        }
        const bool sided = std::abs(area) > 1e-6 * reach;  // less is within the rounding of a UV stored in floats
        out.flat_uv += !sided;
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto& t = m.corner_tangents[first + i];
            const std::uint32_t v = m.corners[first + i];
            const Double3& normal = m.vertex_normals.empty() ? m.corner_normals[first + i] : m.vertex_normals[v];
            const auto add = [&](BadTangent::Kind kind) { out.bad.push_back({f, i, v, kind}); };
            const double size = length(t[0], t[1], t[2]);
            if (!(size >= 0.5) || !std::isfinite(size) || std::abs(t[3]) != 1) add(BadTangent::Kind::missing);
            else if (sided && (t[3] > 0) != (area > 0)) add(BadTangent::Kind::mirrored);
            if (!(std::abs(length(normal[0], normal[1], normal[2]) - 1) <= 0.01)) add(BadTangent::Kind::normal);
        }
    }
    return out;
}

} // namespace uzasset
