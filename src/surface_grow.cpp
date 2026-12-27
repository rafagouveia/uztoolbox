#include "uzasset/surface_grow.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <tuple>

namespace uzasset {
namespace {

using fbx::Double2;
using fbx::Double3;
using fbx::Double4;
using Index = std::uint32_t;

// Which point every corner of the faces stands on. The surface has one, and so has each UV layer.
struct Net {
    std::vector<Index> corners;
    std::size_t points{};
};

struct Edges {
    std::vector<std::array<Index, 2>> ends;
    std::vector<Index> faces;      // how many faces have the edge
    std::vector<Index> of_corner;  // the edge from a corner to the next one of its face
};

struct Corner {
    Index before, after;  // the corners beside it in its face
};

std::vector<Corner> neighbours(const std::vector<Index>& offsets) {
    std::vector<Corner> out(offsets.back());
    for (std::size_t f = 0; f + 1 < offsets.size(); ++f)
        for (Index c = offsets[f]; c < offsets[f + 1]; ++c) out[c] = {c == offsets[f] ? offsets[f + 1] - 1 : c - 1, c + 1 == offsets[f + 1] ? offsets[f] : c + 1};
    return out;
}

Edges edges_of(const Net& net, const std::vector<Corner>& beside) {
    const std::size_t n = net.corners.size();
    std::vector<std::array<Index, 2>> pair(n);
    for (std::size_t c = 0; c < n; ++c) {
        const Index a = net.corners[c], b = net.corners[beside[c].after];
        pair[c] = {std::min(a, b), std::max(a, b)};
    }
    std::vector<Index> order(n);
    std::iota(order.begin(), order.end(), Index{0});
    std::sort(order.begin(), order.end(), [&](Index a, Index b) { return std::tie(pair[a], a) < std::tie(pair[b], b); });
    Edges e;
    e.of_corner.resize(n);
    for (const Index c : order) {
        if (e.ends.empty() || e.ends.back() != pair[c]) e.ends.push_back(pair[c]), e.faces.push_back(0);
        ++e.faces.back();
        e.of_corner[c] = static_cast<Index>(e.ends.size() - 1);
    }
    return e;
}

// What a point of a net does at its border: 0 it lies inside, 1 on a border that runs through it, 2 it stays where it is.
enum class Place : std::uint8_t { inside, border, fixed };

struct Border {
    std::vector<Place> place;
    std::vector<std::array<Index, 2>> along;  // the two neighbours on the border
};

Border border_of(const Net& net, const Edges& e, bool smooth) {
    std::vector<std::uint8_t> open(net.points), used(net.points);
    std::vector<bool> crowded(net.points);
    Border b{std::vector<Place>(net.points, Place::inside), std::vector<std::array<Index, 2>>(net.points)};
    for (std::size_t i = 0; i < e.ends.size(); ++i)
        for (int side = 0; side < 2; ++side) {
            const Index p = e.ends[i][static_cast<std::size_t>(side)], other = e.ends[i][static_cast<std::size_t>(1 - side)];
            used[p] = 1;
            if (e.faces[i] > 2) crowded[p] = true;
            if (e.faces[i] != 1) continue;
            if (open[p] < 2) b.along[p][open[p]] = other;
            if (open[p] < 3) ++open[p];
        }
    for (std::size_t p = 0; p < net.points; ++p)
        if (!used[p] || crowded[p]) b.place[p] = Place::fixed;
        else if (open[p]) b.place[p] = smooth && open[p] == 2 ? Place::border : Place::fixed;
    return b;
}

template <std::size_t N>
using Row = std::array<double, N>;

template <std::size_t N>
void add(Row<N>& to, const Row<N>& what, double times = 1) {
    for (std::size_t i = 0; i < N; ++i) to[i] += what[i] * times;
}

template <std::size_t N>
Row<N> times(Row<N> a, double by) {
    for (double& x : a) x *= by;
    return a;
}

// The values of one level: those of the points, moved, then the edges, then the faces. straight: nothing is smoothed.
template <std::size_t N>
std::vector<Row<N>> refined(const Net& net, const std::vector<Index>& offsets, const Edges& e, const Border& border, const std::vector<Row<N>>& v, bool straight) {
    const std::size_t points = net.points, faces = offsets.size() - 1;
    std::vector<Row<N>> out(points + e.ends.size() + faces);
    for (std::size_t f = 0; f < faces; ++f) {
        Row<N>& centre = out[points + e.ends.size() + f];
        for (Index c = offsets[f]; c < offsets[f + 1]; ++c) add(centre, v[net.corners[c]], 1. / (offsets[f + 1] - offsets[f]));
    }
    std::vector<Row<N>> centres(straight ? 0 : e.ends.size());  // the sum of the two faces of an edge
    std::vector<Row<N>> faces_at(straight ? 0 : points), edges_at(straight ? 0 : points);
    std::vector<Index> count(straight ? 0 : points), edge_count(straight ? 0 : points);
    if (!straight)
        for (std::size_t f = 0; f < faces; ++f)
            for (Index c = offsets[f]; c < offsets[f + 1]; ++c) {
                const Row<N>& centre = out[points + e.ends.size() + f];
                add(centres[e.of_corner[c]], centre);
                add(faces_at[net.corners[c]], centre), ++count[net.corners[c]];
            }
    for (std::size_t i = 0; i < e.ends.size(); ++i) {
        const auto [a, b] = e.ends[i];
        Row<N> middle{};
        add(middle, v[a], .5), add(middle, v[b], .5);
        if (!straight) add(edges_at[a], middle), add(edges_at[b], middle), ++edge_count[a], ++edge_count[b];
        if (!straight && e.faces[i] == 2) middle = times(middle, .5), add(middle, centres[i], .25);
        out[points + i] = middle;
    }
    for (std::size_t p = 0; p < points; ++p) {
        if (straight || border.place[p] == Place::fixed) {
            out[p] = v[p];
        } else if (border.place[p] == Place::border) {
            out[p] = times(v[p], .75);
            add(out[p], v[border.along[p][0]], .125), add(out[p], v[border.along[p][1]], .125);
        } else {
            const double n = count[p];
            out[p] = times(v[p], (n - 3) / n);
            add(out[p], faces_at[p], 1 / (n * n)), add(out[p], edges_at[p], 2 / (n * edge_count[p]));
        }
    }
    return out;
}

// Where endless levels bring the points of a net of quads.
template <std::size_t N>
std::vector<Row<N>> at_limit(const Net& net, const std::vector<Corner>& beside, const Edges& e, const Border& border, const std::vector<Row<N>>& v) {
    std::vector<Row<N>> near(net.points), across(net.points), out(net.points);
    std::vector<Index> count(net.points);
    for (const auto& [a, b] : e.ends) add(near[a], v[b]), add(near[b], v[a]);
    for (std::size_t c = 0; c < net.corners.size(); ++c) add(across[net.corners[c]], v[net.corners[beside[beside[c].after].after]]), ++count[net.corners[c]];
    for (std::size_t p = 0; p < net.points; ++p) {
        if (border.place[p] == Place::fixed) {
            out[p] = v[p];
        } else if (border.place[p] == Place::border) {
            out[p] = times(v[p], 4. / 6);
            add(out[p], v[border.along[p][0]], 1. / 6), add(out[p], v[border.along[p][1]], 1. / 6);
        } else {
            const double n = count[p], whole = n * (n + 5);
            out[p] = times(v[p], n * n / whole);
            add(out[p], near[p], 4 / whole), add(out[p], across[p], 1 / whole);
        }
    }
    return out;
}

Net refined_net(const Net& net, const std::vector<Index>& offsets, const Edges& e, const std::vector<Corner>& beside) {
    const std::size_t n = net.corners.size(), faces = offsets.size() - 1;
    Net out{std::vector<Index>(4 * n), net.points + e.ends.size() + faces};
    for (std::size_t f = 0; f < faces; ++f)
        for (Index c = offsets[f]; c < offsets[f + 1]; ++c) {
            out.corners[4 * c] = net.corners[c];
            out.corners[4 * c + 1] = static_cast<Index>(net.points + e.of_corner[c]);
            out.corners[4 * c + 2] = static_cast<Index>(net.points + e.ends.size() + f);
            out.corners[4 * c + 3] = static_cast<Index>(net.points + e.of_corner[beside[c].before]);
        }
    return out;
}

template <std::size_t N>
std::vector<Row<N>> refined_corners(const std::vector<Row<N>>& v, const std::vector<Index>& offsets, const std::vector<Corner>& beside) {
    std::vector<Row<N>> out(4 * v.size());
    for (std::size_t f = 0; f + 1 < offsets.size(); ++f) {
        Row<N> centre{};
        for (Index c = offsets[f]; c < offsets[f + 1]; ++c) add(centre, v[c], 1. / (offsets[f + 1] - offsets[f]));
        for (Index c = offsets[f]; c < offsets[f + 1]; ++c) {
            out[4 * c] = v[c], out[4 * c + 2] = centre;
            add(out[4 * c + 1], v[c], .5), add(out[4 * c + 1], v[beside[c].after], .5);
            add(out[4 * c + 3], v[c], .5), add(out[4 * c + 3], v[beside[c].before], .5);
        }
    }
    return out;
}

template <class T>
std::vector<T> for_every_corner(const std::vector<T>& of_faces, const std::vector<Index>& offsets) {
    std::vector<T> out;
    if (of_faces.empty()) return out;
    out.reserve(offsets.back());
    for (std::size_t f = 0; f < of_faces.size(); ++f) out.insert(out.end(), offsets[f + 1] - offsets[f], of_faces[f]);
    return out;
}

// Calls back with every point of the next level and the points of this one that it lies between.
template <class Take>
void parents(const Net& net, const std::vector<Index>& offsets, const Edges& e, Take take) {
    std::vector<Index> of(1);
    for (Index p = 0; p < net.points; ++p) of[0] = p, take(of);
    for (const auto& [a, b] : e.ends) of = {a, b}, take(of);
    for (std::size_t f = 0; f + 1 < offsets.size(); ++f) of.assign(net.corners.begin() + offsets[f], net.corners.begin() + offsets[f + 1]), take(of);
}

fbx::Skin refined_skin(const fbx::Skin& skin, const Net& net, const std::vector<Index>& offsets, const Edges& e) {
    fbx::Skin out;
    out.offsets.push_back(0);
    std::map<Index, double> sum;
    parents(net, offsets, e, [&](const std::vector<Index>& of) {
        sum.clear();
        for (const Index p : of)
            for (Index w = skin.offsets[p]; w < skin.offsets[p + 1]; ++w) sum[skin.weights[w].bone] += skin.weights[w].weight / static_cast<double>(of.size());
        for (const auto& [bone, weight] : sum) out.weights.push_back({bone, weight});
        out.offsets.push_back(static_cast<Index>(out.weights.size()));
    });
    return out;
}

std::vector<double> refined_numbers(const fbx::Attribute& a, const Net& net, const std::vector<Index>& offsets, const Edges& e) {
    std::vector<double> out;
    parents(net, offsets, e, [&](const std::vector<Index>& of) {
        double value = 0;
        std::ptrdiff_t most = 0;
        for (const Index p : of) {
            if (a.kind == fbx::Attribute::Kind::real) {
                value += a.values[p] / static_cast<double>(of.size());
                continue;
            }
            const std::ptrdiff_t same = std::count_if(of.begin(), of.end(), [&](Index q) { return a.values[q] == a.values[p]; });
            if (same > most) most = same, value = a.values[p];
        }
        out.push_back(value);
    });
    return out;
}

// The corners of one point with one UV are one point of the UV.
Net uv_net(const std::vector<Double2>& uv, const std::vector<Index>& corners, std::vector<Row<2>>& values) {
    std::vector<Index> order(corners.size());
    std::iota(order.begin(), order.end(), Index{0});
    const auto key = [&](Index c) { return std::tie(corners[c], uv[c][0], uv[c][1]); };
    std::sort(order.begin(), order.end(), [&](Index a, Index b) { return key(a) < key(b); });
    Net net{std::vector<Index>(corners.size()), 0};
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (!i || key(order[i - 1]) != key(order[i])) values.push_back(uv[order[i]]), ++net.points;
        net.corners[order[i]] = static_cast<Index>(net.points - 1);
    }
    return net;
}

void refuse_torn(const fbx::Mesh& m, const Edges& e) {
    std::vector<std::array<Double3, 2>> open;
    for (std::size_t i = 0; i < e.ends.size(); ++i)
        if (e.faces[i] == 1) {
            const Double3 a = m.positions[e.ends[i][0]], b = m.positions[e.ends[i][1]];
            open.push_back({std::min(a, b), std::max(a, b)});
        }
    std::sort(open.begin(), open.end());
    std::size_t twice = 0;
    for (std::size_t i = 1; i < open.size(); ++i) twice += open[i] == open[i - 1];
    if (twice) throw std::invalid_argument("mesh " + m.name + ": " + std::to_string(twice) + " edges are open only because their points are there twice; join the points first");
}

// The normal of a vertex: those of its faces, each by the angle that the face has there.
std::vector<Double3> normals_by_angle(const fbx::Mesh& m) {
    std::vector<Double3> out(m.positions.size());
    const auto way = [](const Double3& a, const Double3& b) { return Double3{b[0] - a[0], b[1] - a[1], b[2] - a[2]}; };
    const auto cross = [](const Double3& a, const Double3& b) { return Double3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
    const auto length = [](const Double3& a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); };
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        const Index first = m.face_offsets[f], n = m.face_offsets[f + 1] - first;
        const auto at = [&](Index i) -> const Double3& { return m.positions[m.corners[first + i % n]]; };
        Double3 normal{};
        for (Index i = 1; i + 1 < n; ++i) add(normal, cross(way(at(0), at(i)), way(at(0), at(i + 1))));
        const double size = length(normal);
        if (!(size > 0)) continue;
        for (Index i = 0; i < n; ++i) {
            const Double3 u = way(at(i), at(i + n - 1)), v = way(at(i), at(i + 1));
            const double lengths = length(u) * length(v);
            if (lengths > 0) add(out[m.corners[first + i]], normal, std::acos(std::clamp((u[0] * v[0] + u[1] * v[1] + u[2] * v[2]) / lengths, -1., 1.)) / size);
        }
    }
    for (Double3& n : out)
        if (const double size = length(n); size > 0) n = times(n, 1 / size);
    return out;
}

// After a change of the surface: smooth normals where there were some, and no tangents.
void renew_normals(fbx::Mesh& m) {
    const bool had = !m.corner_normals.empty() || !m.vertex_normals.empty();
    m.corner_normals.clear(), m.vertex_normals.clear(), m.corner_tangents.clear();
    if (had) m.vertex_normals = normals_by_angle(m);
}

template <class T>
void twice(std::vector<T>& v) {
    const std::size_t n = v.size();
    v.resize(2 * n);
    std::copy_n(v.begin(), n, v.begin() + static_cast<std::ptrdiff_t>(n));
}

} // namespace

void subdivide(fbx::Mesh& mesh, const SubdivideOptions& o) {
    if (o.levels < 1) throw std::invalid_argument("levels must be 1 or more");
    if (!mesh.face_count()) throw std::invalid_argument("mesh " + mesh.name + " has no faces");
    std::vector<Index> offsets = mesh.face_offsets;
    Net net{mesh.corners, mesh.positions.size()};
    struct Layer {
        Net net;
        std::vector<Row<2>> values;
    };
    std::vector<Layer> layers(mesh.uv_layers.size());
    for (std::size_t i = 0; i < layers.size(); ++i) layers[i].net = uv_net(mesh.uv_layers[i].values, mesh.corners, layers[i].values);

    for (int level = 0; level < o.levels; ++level) {
        const std::vector<Corner> beside = neighbours(offsets);
        const Edges e = edges_of(net, beside);
        if (!level) refuse_torn(mesh, e);
        mesh.positions = refined<3>(net, offsets, e, border_of(net, e, o.border_smooth), mesh.positions, false);
        if (mesh.skin) mesh.skin = refined_skin(*mesh.skin, net, offsets, e);
        for (fbx::Attribute& a : mesh.attributes) a.values = a.domain == fbx::Attribute::Domain::face ? for_every_corner(a.values, offsets) : refined_numbers(a, net, offsets, e);
        for (fbx::ColorLayer& c : mesh.color_layers) c.values = refined_corners<4>(c.values, offsets, beside);
        for (Layer& l : layers) {
            const Edges uv_edges = edges_of(l.net, beside);
            l.values = refined<2>(l.net, offsets, uv_edges, border_of(l.net, uv_edges, false), l.values, !o.uv_smooth);
            l.net = refined_net(l.net, offsets, uv_edges, beside);
        }
        mesh.face_materials = for_every_corner(mesh.face_materials, offsets);
        mesh.face_smooth = for_every_corner(mesh.face_smooth, offsets);
        net = refined_net(net, offsets, e, beside);
        offsets.resize(net.corners.size() / 4 + 1);
        for (std::size_t f = 0; f < offsets.size(); ++f) offsets[f] = static_cast<Index>(4 * f);
    }
    if (o.on_limit) {
        const std::vector<Corner> beside = neighbours(offsets);
        const Edges e = edges_of(net, beside);
        mesh.positions = at_limit<3>(net, beside, e, border_of(net, e, o.border_smooth), mesh.positions);
        if (o.uv_smooth)
            for (Layer& l : layers) {
                const Edges uv_edges = edges_of(l.net, beside);
                l.values = at_limit<2>(l.net, beside, uv_edges, border_of(l.net, uv_edges, false), l.values);
            }
    }
    mesh.face_offsets = std::move(offsets), mesh.corners = std::move(net.corners);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        std::vector<Double2>& uv = mesh.uv_layers[i].values;
        uv.resize(mesh.corners.size());
        for (std::size_t c = 0; c < uv.size(); ++c) uv[c] = layers[i].values[layers[i].net.corners[c]];
    }
    renew_normals(mesh);
}

ShellReport shell(fbx::Mesh& mesh, double thickness, double side) {
    if (!(thickness > 0) || !std::isfinite(thickness)) throw std::invalid_argument("thickness must be more than 0");
    if (!(side >= -1 && side <= 1)) throw std::invalid_argument("side must be from -1 to 1");
    if (!mesh.face_count()) throw std::invalid_argument("mesh " + mesh.name + " has no faces");
    const std::size_t points = mesh.positions.size(), faces = mesh.face_count();
    const std::vector<Double3> normal = normals_by_angle(mesh);
    const std::vector<Corner> beside = neighbours(mesh.face_offsets);
    const Edges e = edges_of({mesh.corners, points}, beside);
    const fbx::Mesh before = mesh;
    ShellReport report;

    twice(mesh.positions);
    for (std::size_t p = 0; p < points; ++p) add(mesh.positions[p], normal[p], thickness * (1 + side) / 2), add(mesh.positions[points + p], normal[p], -thickness * (1 - side) / 2);
    if (mesh.skin) {
        fbx::Skin& s = *mesh.skin;
        const Index n = s.offsets.back();
        twice(s.weights);
        for (std::size_t p = 1; p <= points; ++p) s.offsets.push_back(n + s.offsets[p]);
    }

    // For every corner that comes to the mesh the corner it is a copy of, for every face the face; `inner` moves a corner to the other side.
    std::vector<Index> corner_from, face_from;
    const auto face = [&](std::size_t f) { face_from.push_back(static_cast<Index>(f)), mesh.face_offsets.push_back(static_cast<Index>(mesh.corners.size())); };
    const auto corner = [&](Index c, bool inner) { corner_from.push_back(c), mesh.corners.push_back(static_cast<Index>(before.corners[c] + (inner ? points : 0))); };
    for (std::size_t f = 0; f < faces; ++f) {
        for (Index c = before.face_offsets[f + 1]; c-- > before.face_offsets[f];) corner(c, true);
        face(f);
    }
    for (std::size_t f = 0; f < faces; ++f)
        for (Index c = before.face_offsets[f]; c < before.face_offsets[f + 1]; ++c)
            if (e.faces[e.of_corner[c]] == 1) {
                corner(beside[c].after, false), corner(c, false), corner(c, true), corner(beside[c].after, true);
                face(f), ++report.rim_faces;
            }
    const auto carried = [](auto& values, const std::vector<Index>& from) {
        if (!values.empty())
            for (const Index i : from) {
                const auto value = values[i];
                values.push_back(value);
            }
    };
    for (fbx::UvLayer& l : mesh.uv_layers) carried(l.values, corner_from);
    for (fbx::ColorLayer& l : mesh.color_layers) carried(l.values, corner_from);
    carried(mesh.face_materials, face_from), carried(mesh.face_smooth, face_from);
    for (fbx::Attribute& a : mesh.attributes)
        if (a.domain == fbx::Attribute::Domain::face) carried(a.values, face_from);
        else twice(a.values);

    const auto facing = [&](const std::vector<Double3>& at, std::size_t f, std::size_t shift) {
        Double3 n{};
        const Index first = before.face_offsets[f], size = before.face_offsets[f + 1] - first;
        for (Index i = 0; i < size; ++i) {
            const Double3 &a = at[before.corners[first + i] + shift], &b = at[before.corners[first + (i + 1) % size] + shift];
            for (std::size_t x = 0; x < 3; ++x) n[x] += a[(x + 1) % 3] * b[(x + 2) % 3] - a[(x + 2) % 3] * b[(x + 1) % 3];
        }
        return n;
    };
    for (std::size_t f = 0; f < faces; ++f) {
        const Double3 was = facing(before.positions, f, 0);
        for (const std::size_t shift : {std::size_t{0}, points}) {
            const Double3 now = facing(mesh.positions, f, shift);
            report.folded_faces += was[0] * now[0] + was[1] * now[1] + was[2] * now[2] < 0;
        }
    }
    const Edges after = edges_of({mesh.corners, mesh.positions.size()}, neighbours(mesh.face_offsets));
    report.open_edges = static_cast<std::size_t>(std::count_if(after.faces.begin(), after.faces.end(), [](Index n) { return n != 2; }));
    renew_normals(mesh);
    return report;
}

} // namespace uzasset
