#include "uzasset/surface_lay.hpp"

#include "uzasset/bake.hpp"
#include "uzasset/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace uzasset {
namespace {

using D3 = fbx::Double3;

D3 add(const D3& a, const D3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
D3 sub(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
D3 mul(const D3& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double length(const D3& a) { return std::sqrt(dot(a, a)); }
D3 unit(const D3& a) {
    const double n = length(a);
    return n > 1e-300 ? mul(a, 1 / n) : D3{};
}
Vec3 vec(const D3& a) { return {a[0], a[1], a[2]}; }

constexpr double kExact = 0.00005;  // metres

// The target and the questions to it, always for many points at once.
struct Target {
    IndexedMesh mesh;
    std::vector<D3> normals;  // smooth, per point
    std::vector<D3> flat;     // per triangle, of the whole face it belongs to; empty when the smooth ones are asked for

    Target(const fbx::Mesh& source, bool flat_faces) : mesh(triangles_of(source)) {
        if (mesh.triangles.empty()) throw std::invalid_argument("the target has no face");
        for (std::size_t t = 0; flat_faces && t < mesh.triangles.size(); ++t) {
            const std::uint32_t f = mesh.source_triangle[t], first = source.face_offsets[f], n = source.face_offsets[f + 1] - first;
            const D3& from = source.positions[source.corners[first]];
            D3 sum{};
            for (std::uint32_t k = 1; k + 1 < n; ++k)
                sum = add(sum, cross(sub(source.positions[source.corners[first + k]], from), sub(source.positions[source.corners[first + k + 1]], from)));
            flat.push_back(unit(sum));
        }
        const JoinedPlaces skin = join_places(source);
        const std::vector<D3> at_place = smooth_normals(source, skin);
        for (std::size_t v = 0; v < source.positions.size(); ++v) normals.push_back(at_place[skin.place[v]]);
    }
    D3 corner(std::uint32_t t, int k) const {
        const Vec3& p = mesh.positions[mesh.triangles[t][k]];
        return {p.x, p.y, p.z};
    }
    D3 place(const SurfacePlace& p) const {
        D3 at{};
        for (int k = 0; k < 3; ++k) at = add(at, mul(corner(p.triangle, k), p.share[k]));
        return at;
    }
    D3 normal(const SurfacePlace& p) const {
        if (!flat.empty() && length(flat[p.triangle]) > .5) return flat[p.triangle];
        D3 n{};
        for (int k = 0; k < 3; ++k) n = add(n, mul(normals[mesh.triangles[p.triangle][k]], p.share[k]));
        if (length(n) < 1e-9) n = cross(sub(corner(p.triangle, 1), corner(p.triangle, 0)), sub(corner(p.triangle, 2), corner(p.triangle, 0)));
        return unit(n);
    }
};

std::vector<Vec3> vectors(const std::vector<D3>& points) {
    std::vector<Vec3> out;
    out.reserve(points.size());
    for (const D3& p : points) out.push_back(vec(p));
    return out;
}

// The place of every point on the target after one laying; `found` is 0 where the target has nothing in the direction.
std::vector<D3> laid(const Target& target, const std::vector<D3>& points, const std::vector<D3>& directions, const LayOptions& o, std::vector<std::uint8_t>& found) {
    std::vector<D3> out = points;
    found.assign(points.size(), 1);
    if (o.way == LayOptions::Way::nearest) {
        const std::vector<Vec3> asked = vectors(points);
        const std::vector<SurfacePlace> places = nearest_places(asked, target.mesh);
        const std::vector<double> side = o.side == LayOptions::Side::above || o.distance == 0 && o.side == LayOptions::Side::on ? std::vector<double>() : signed_distances(asked, target.mesh);
        for (std::size_t i = 0; i < points.size(); ++i) {
            const D3 at = target.place(places[i]);
            if (o.side == LayOptions::Side::above) {
                out[i] = add(at, mul(target.normal(places[i]), o.distance));
                continue;
            }
            const double inside = !side.empty() && side[i] < 0 ? -1 : 1;
            const D3 way = sub(points[i], at);
            const double n = length(way);
            const D3 away = n > 1e-9 ? mul(way, inside / n) : target.normal(places[i]);  // out of the target
            if (o.side == LayOptions::Side::outside) {
                if (inside < 0 || n < o.distance) out[i] = add(at, mul(away, o.distance));
            } else {
                out[i] = add(at, mul(away, inside * o.distance));
            }
        }
        return out;
    }
    std::vector<BakeRay> rays;
    for (const double sign : {1.0, -1.0})
        for (std::size_t i = 0; i < points.size(); ++i) {
            const D3 d = mul(directions[i], sign);
            rays.push_back({vec(points[i]), vec(length(d) > .5 ? d : D3{0, 0, 1}), std::numeric_limits<float>::max()});
        }
    const std::vector<BakeRayHit> hits = bake_trace(target.mesh, rays, false);
    for (std::size_t i = 0; i < points.size(); ++i) {
        const BakeRayHit &front = hits[i], &back = hits[points.size() + i];
        const bool to_front = front.triangle != UINT32_MAX, to_back = o.back && back.triangle != UINT32_MAX;
        if (length(directions[i]) < .5 || (!to_front && !to_back)) {
            found[i] = 0;
            continue;
        }
        const bool forwards = to_front && (!to_back || front.t <= back.t);
        const std::uint32_t t = forwards ? front.triangle : back.triangle;
        // Where the line meets the plane of the triangle, in the accuracy of the document.
        const D3 a = target.corner(t, 0), plane = unit(cross(sub(target.corner(t, 1), a), sub(target.corner(t, 2), a)));
        const double slope = dot(directions[i], plane);
        const double s = std::abs(slope) > 1e-6 ? dot(sub(a, points[i]), plane) / slope : (forwards ? front.t : -back.t);
        const D3 at = add(points[i], mul(directions[i], s));
        if (o.side == LayOptions::Side::above) {
            const D3 b = target.corner(t, 1), c = target.corner(t, 2), full = cross(sub(b, a), sub(c, a));
            const double whole = dot(full, full), u = dot(cross(sub(c, b), sub(at, b)), full) / whole, v = dot(cross(sub(a, c), sub(at, c)), full) / whole;
            const SurfacePlace place{t, {u, v, 1 - u - v}, 0};
            out[i] = add(at, mul(target.normal(place), o.distance));
            continue;
        }
        const D3 away = mul(directions[i], slope < 0 ? -1 : 1);  // along the line, out of the target
        const double height = dot(sub(points[i], at), away);
        if (o.side == LayOptions::Side::outside) {
            if (height < o.distance) out[i] = add(at, mul(away, o.distance));
        } else {
            out[i] = add(at, mul(away, height < 0 ? -o.distance : o.distance));
        }
    }
    return out;
}

} // namespace

IndexedMesh triangles_of(const fbx::Mesh& mesh) {
    IndexedMesh out;
    out.positions = vectors(mesh.positions);
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        const std::uint32_t first = mesh.face_offsets[f], n = mesh.face_offsets[f + 1] - first;
        const auto corner = [&](std::uint32_t k) { return mesh.corners[first + k % n]; };
        std::uint32_t from = 0;
        if (n == 4) {  // the other diagonal where a corner of the quad goes in
            const auto p = [&](std::uint32_t k) { return mesh.positions[corner(k)]; };
            const D3 middle = sub(p(2), p(0));
            if (dot(cross(middle, sub(p(1), p(0))), cross(middle, sub(p(3), p(0)))) > 0) from = 1;
        }
        for (std::uint32_t k = 1; k + 1 < n; ++k) {
            const std::array<std::uint32_t, 3> t{corner(from), corner(from + k), corner(from + k + 1)};
            const D3 a = mesh.positions[t[0]];
            if (length(cross(sub(mesh.positions[t[1]], a), sub(mesh.positions[t[2]], a))) < 1e-18) continue;
            out.triangles.push_back(t);
            out.source_triangle.push_back(static_cast<std::uint32_t>(f));
        }
    }
    out.material_domain.assign(out.triangles.size(), 0);
    return out;
}

LayReport lay_on(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<double>& shares, const fbx::Mesh& target_mesh, const LayOptions& o) {
    if (shares.size() != mesh.positions.size()) throw std::invalid_argument("a share is needed for every vertex");
    if (o.way == LayOptions::Way::axis && length(o.axis) < 1e-9) throw std::invalid_argument("the axis has no direction");
    const Target target(target_mesh, o.side == LayOptions::Side::above && o.flat);
    const fbx::Mesh before = mesh;
    LayReport report;
    std::vector<double> share(skin.size(), 1);
    for (std::size_t v = 0; v < shares.size(); ++v) share[skin.place[v]] = std::min(share[skin.place[v]], shares[v]);
    std::vector<D3> old(skin.size());
    std::vector<std::uint32_t> on;
    for (std::uint32_t i = 0; i < skin.size(); ++i) {
        old[i] = mesh.positions[skin.vertex[i]];
        if (share[i] > 0) on.push_back(i);
    }
    const std::vector<D3> old_normals = smooth_normals(mesh, skin);
    std::vector<D3> at = old;
    const auto ask = [&](std::vector<std::uint8_t>& found) {
        std::vector<D3> points, directions;
        for (const std::uint32_t i : on) points.push_back(at[i]), directions.push_back(o.way == LayOptions::Way::axis ? unit(o.axis) : old_normals[i]);
        std::vector<D3> to = laid(target, points, directions, o, found);
        for (std::uint32_t r = 1; r < o.settle && o.way == LayOptions::Way::nearest && o.side != LayOptions::Side::above && o.distance > 0; ++r) {
            std::vector<std::uint8_t> again;
            std::vector<D3> next = laid(target, to, directions, o, again);
            double most = 0;
            for (std::size_t k = 0; k < to.size(); ++k) most = std::max(most, length(sub(next[k], to[k])));
            to = std::move(next);
            if (most < 1e-7) break;
        }
        return to;
    };
    std::vector<std::uint8_t> found;
    std::vector<D3> to = ask(found);
    // What is out of reach leaves the region before anything moves.
    {
        std::vector<std::uint32_t> kept;
        std::vector<D3> kept_to;
        for (std::size_t k = 0; k < on.size(); ++k)
            if (found[k] && (o.limit <= 0 || length(sub(to[k], old[on[k]])) <= o.limit)) kept.push_back(on[k]), kept_to.push_back(to[k]);
        report.out_of_reach = on.size() - kept.size();
        on = std::move(kept), to = std::move(kept_to);
    }
    std::vector<std::uint8_t> border(skin.size());  // the edge of an open mesh is laid, not evened: a hem keeps its line
    if (o.smooth) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> faces;
        for (std::size_t f = 0; f < mesh.face_count(); ++f)
            for (std::uint32_t c = mesh.face_offsets[f]; c < mesh.face_offsets[f + 1]; ++c) {
                const std::uint32_t a = skin.place[mesh.corners[c]], b = skin.place[mesh.corners[c + 1 < mesh.face_offsets[f + 1] ? c + 1 : mesh.face_offsets[f]]];
                ++faces[std::minmax(a, b)];
            }
        for (const auto& [edge, n] : faces)
            if (n == 1) border[edge.first] = border[edge.second] = 1;
    }
    for (std::size_t k = 0; k < on.size(); ++k) at[on[k]] = to[k];
    for (std::uint32_t r = 0; r < o.smooth; ++r) {
        std::vector<D3> even;
        for (const std::uint32_t i : on) {
            const std::uint32_t s = skin.start[i], e = skin.start[i + 1];
            D3 mean{};
            for (std::uint32_t j = s; j < e; ++j) mean = add(mean, at[skin.next[j]]);
            even.push_back(border[i] || e == s ? at[i] : mul(add(at[i], mul(mean, 1.0 / (e - s))), .5));
        }
        for (std::size_t k = 0; k < on.size(); ++k) at[on[k]] = even[k];
        to = ask(found);
        for (std::size_t k = 0; k < on.size(); ++k)
            if (found[k]) at[on[k]] = to[k];
    }
    std::vector<std::uint8_t> free(skin.size());
    for (const std::uint32_t i : on) {
        free[i] = 1;
        if (share[i] < 1) at[i] = add(old[i], mul(sub(at[i], old[i]), share[i]));
        for (const double c : at[i])
            if (!std::isfinite(c)) throw std::invalid_argument("a point has no finite place after the laying");
    }
    for (std::size_t v = 0; v < mesh.positions.size(); ++v) {
        const std::uint32_t i = skin.place[v];
        if (!free[i]) continue;
        ++report.in_region;
        report.way.push_back(length(sub(at[i], old[i])));
        if (at[i] == old[i]) continue;
        mesh.positions[v] = at[i];
        ++report.moved;
    }
    // Measured again from the result, for the ways that say how far from the target a point has to be.
    if (o.side != LayOptions::Side::above && (o.way == LayOptions::Way::nearest || o.distance == 0)) {
        std::vector<Vec3> whole;
        for (const std::uint32_t i : on)
            if (share[i] == 1) whole.push_back(vec(at[i]));
        if (!whole.empty()) {
            if (o.side == LayOptions::Side::outside)
                for (const double d : signed_distances(whole, target.mesh)) report.error.push_back(std::max(0.0, o.distance - d));
            else
                for (const double d : distances_to_surface(whole, target.mesh)) report.error.push_back(std::abs(o.distance - d));
        }
        report.off = static_cast<std::size_t>(std::count_if(report.error.begin(), report.error.end(), [](double e) { return e > kExact; }));
    }
    if (report.moved) turn_normals(mesh, skin, old_normals);
    report.turned_faces = count_turned_faces(before, mesh);
    return report;
}

} // namespace uzasset
