// geometry.crossings: which parts of a posed mesh pass through each other, how long the cut is and how deep. geometry.visible: how much of the open every
// face or point sees over the frames, and what stands in the way. Both read one uzasset.poses/1 document and write none of its geometry.
#include "uzasset/operation_families.hpp"
#include "uzasset/poses.hpp"
#include "uzasset/source_ops.hpp"
#include "uzasset/triangle_tree.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
using Rows = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(const Vec3& a, const Vec3& b, double t) { return {a.x + b.x * t, a.y + b.y * t, a.z + b.z * t}; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unit(const Vec3& a) { return add({}, a, 1.0 / std::max(std::sqrt(dot(a, a)), 1e-300)); }

std::vector<TriangleTree::Triangle> triangles_of(const poses::Scene& s, const std::vector<std::uint32_t>& faces) {
    std::vector<TriangleTree::Triangle> out;
    for (const std::uint32_t f : faces) out.push_back(s.triangles[f]);
    return out;
}

// What of a part does not change with the pose.
struct Shape {
    std::vector<TriangleTree::Triangle> triangles;
    std::vector<char> rim;                                              // has an edge that no other triangle of the part has: the part was cut from the rest there
    std::map<std::uint32_t, std::vector<std::uint32_t>> around;         // the triangles at a point

    explicit Shape(std::vector<TriangleTree::Triangle> t) : triangles(std::move(t)), rim(triangles.size(), 0) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
        const auto edge = [](std::uint32_t a, std::uint32_t b) { return std::minmax(a, b); };
        for (std::uint32_t i = 0; i < triangles.size(); ++i)
            for (std::size_t k = 0; k < 3; ++k) {
                ++edges[edge(triangles[i][k], triangles[i][(k + 1) % 3])];
                around[triangles[i][k]].push_back(i);
            }
        for (std::size_t i = 0; i < triangles.size(); ++i)
            for (std::size_t k = 0; k < 3; ++k)
                if (edges[edge(triangles[i][k], triangles[i][(k + 1) % 3])] == 1) rim[i] = 1;
    }

    // How deep a point lies behind the part; 0 in front of it, out of reach or where the border is nearest. At an edge or a corner all its triangles decide together (Baerentzen and Aanaes 2005).
    double behind(const TriangleTree& tree, const Vec3& p, double reach) const {
        const TriangleTree::Nearest n = tree.nearest(p, reach);
        if (n.triangle == SIZE_MAX) return 0.0;
        const TriangleTree::Triangle& t = triangles[n.triangle];
        std::array<std::uint32_t, 3> on{};
        std::size_t corners = 0;
        for (std::size_t k = 0; k < 3; ++k)
            if (n.on >> k & 1u) on[corners++] = t[k];
        Vec3 normal{};
        const auto weigh = [&](std::uint32_t i) {
            const Vec3 a = tree.corner(i, 0), b = tree.corner(i, 1), c = tree.corner(i, 2);
            double weight = 1.0;
            if (corners == 1) {
                const int k = triangles[i][0] == on[0] ? 0 : triangles[i][1] == on[0] ? 1 : 2;
                const Vec3 q = tree.corner(i, k);
                weight = std::acos(std::clamp(dot(unit(sub(tree.corner(i, (k + 1) % 3), q)), unit(sub(tree.corner(i, (k + 2) % 3), q))), -1.0, 1.0));
            }
            normal = add(normal, unit(cross(sub(b, a), sub(c, a))), weight);
        };
        if (corners == 3) {
            if (rim[n.triangle]) return 0.0;
            weigh(static_cast<std::uint32_t>(n.triangle));
        } else {
            for (const std::uint32_t i : around.at(on[0])) {
                if (corners == 2 && triangles[i][0] != on[1] && triangles[i][1] != on[1] && triangles[i][2] != on[1]) continue;
                if (rim[i]) return 0.0;
                weigh(i);
            }
        }
        return dot(sub(p, n.point), normal) < 0.0 ? n.distance : 0.0;
    }
};

// How far the piece of `mine` that hangs on the triangles `start` lies behind `other`: from their points on, over the triangles, as long as the points are inside.
double depth_of(const Shape& mine, const TriangleTree& tree, const std::set<std::uint32_t>& start, const Shape& other, const TriangleTree& surface, double reach) {
    const Vec3 low = surface.low(), high = surface.high();
    std::set<std::uint32_t> known;
    std::vector<std::uint32_t> open(start.begin(), start.end());
    std::vector<char> taken(mine.triangles.size(), 0);
    for (const std::uint32_t i : open) taken[i] = 1;
    double deepest = 0.0;
    while (!open.empty()) {
        const std::uint32_t i = open.back();
        open.pop_back();
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t point = mine.triangles[i][static_cast<std::size_t>(k)];
            if (!known.insert(point).second) continue;
            const Vec3 p = tree.corner(i, k);
            if (!(p.x > low.x && p.x < high.x && p.y > low.y && p.y < high.y && p.z > low.z && p.z < high.z)) continue;
            const double d = other.behind(surface, p, reach);
            if (d <= 0.0) continue;
            deepest = std::max(deepest, d);
            for (const std::uint32_t next : mine.around.at(point))
                if (!taken[next]) taken[next] = 1, open.push_back(next);
        }
    }
    return deepest;
}

struct Touch {
    Rows rows;
    double cut{}, depth{};
};

Json head(const std::string& operation, Json files) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(files)}, {"coordinate_contract", {{"units", "metres"}, {"frame", "as in the document"}}}};
}

Result crossings(const std::string& operation, const Json& p, const poses::Scene& s, Json files, const fs::path& out) {
    if (s.pairs.empty()) throw std::invalid_argument("poses: there is no pair to look at");
    const double reach = p.at("reach").get<double>(), deep = p.at("deep").get<double>(), long_cut = p.at("cut").get<double>();
    const auto few = p.at("few").get<std::size_t>();
    const auto threads = p.at("threads").get<unsigned>();
    std::vector<Shape> shapes;
    std::vector<TriangleTree> first;
    for (const poses::Part& part : s.parts) shapes.emplace_back(triangles_of(s, part.faces));
    const float* start = s.rest.empty() ? s.clips[0].positions.data() : s.rest.data();
    for (const Shape& shape : shapes) first.emplace_back(shape.triangles, start);

    const auto look = [&](std::vector<TriangleTree>& trees, const poses::Pair& pair) {
        const Vec3 al = trees[pair.a].low(), ah = trees[pair.a].high(), bl = trees[pair.b].low(), bh = trees[pair.b].high();
        if (al.x > bh.x || bl.x > ah.x || al.y > bh.y || bl.y > ah.y || al.z > bh.z || bl.z > ah.z) return Rows{};
        return pair.a == pair.b ? trees[pair.a].crossings() : trees[pair.a].crossings(trees[pair.b]);
    };
    // What crosses at rest already is how the piece is made: it does not count in any frame.
    std::vector<Rows> known(s.pairs.size());
    if (!s.rest.empty()) poses::parallel(s.pairs.size(), threads, [&](std::size_t i) { known[i] = look(first, s.pairs[i]); });

    struct Job { std::size_t clip, frame; };
    std::vector<Job> jobs;
    for (std::size_t c = 0; c < s.clips.size(); ++c)
        for (std::size_t f = 0; f < s.clips[c].frames.size(); ++f) jobs.push_back({c, f});
    std::vector<std::vector<Touch>> found(jobs.size());
    // One set of trees goes from frame to frame; only its boxes move.
    std::vector<std::unique_ptr<std::vector<TriangleTree>>> idle;
    std::mutex lock;
    poses::parallel(jobs.size(), threads, [&](std::size_t j) {
        std::unique_ptr<std::vector<TriangleTree>> trees;
        {
            const std::lock_guard hold(lock);
            if (!idle.empty()) trees = std::move(idle.back()), idle.pop_back();
        }
        if (!trees) trees = std::make_unique<std::vector<TriangleTree>>(first);
        const float* points = s.clips[jobs[j].clip].positions.data() + jobs[j].frame * s.points * 3;
        for (TriangleTree& t : *trees) t.fit(points);
        std::vector<Touch> touches(s.pairs.size());
        for (std::size_t i = 0; i < s.pairs.size(); ++i) {
            const poses::Pair& pair = s.pairs[i];
            const Rows all = look(*trees, pair);
            Touch& touch = touches[i];
            std::set_difference(all.begin(), all.end(), known[i].begin(), known[i].end(), std::back_inserter(touch.rows));
            if (!known[i].empty() && touch.rows.size() < few) touch.rows.clear();
            if (touch.rows.empty()) continue;
            std::set<std::uint32_t> a, b;
            for (const auto& [x, y] : touch.rows) a.insert(x), b.insert(y);
            double low[3] = {HUGE_VAL, HUGE_VAL, HUGE_VAL}, high[3] = {-HUGE_VAL, -HUGE_VAL, -HUGE_VAL}, sum = 0.0;
            for (const std::uint32_t y : b) {
                const TriangleTree& tree = (*trees)[pair.b];
                const Vec3 u = tree.corner(y, 0), v = tree.corner(y, 1), w = tree.corner(y, 2);
                const double m[3] = {(u.x + v.x + w.x) / 3, (u.y + v.y + w.y) / 3, (u.z + v.z + w.z) / 3};
                for (int k = 0; k < 3; ++k) low[k] = std::min(low[k], m[k]), high[k] = std::max(high[k], m[k]);
            }
            for (int k = 0; k < 3; ++k) sum += (high[k] - low[k]) * (high[k] - low[k]);
            touch.cut = std::sqrt(sum);
            if (pair.depth && pair.a != pair.b)
                touch.depth = std::max(depth_of(shapes[pair.a], (*trees)[pair.a], a, shapes[pair.b], (*trees)[pair.b], reach),
                                       depth_of(shapes[pair.b], (*trees)[pair.b], b, shapes[pair.a], (*trees)[pair.a], reach));
        }
        found[j] = std::move(touches);
        const std::lock_guard hold(lock);
        idle.push_back(std::move(trees));
    });

    poses::Writer writer;
    Json clips = Json::array(), written = Json::array(), rest = Json::array();
    for (std::size_t i = 0; i < s.pairs.size(); ++i)
        if (!known[i].empty()) rest.push_back({{"a", s.parts[s.pairs[i].a].name}, {"b", s.parts[s.pairs[i].b].name}, {"triangles", known[i].size()}});
    std::size_t clashes = 0, j = 0;
    for (const poses::Clip& clip : s.clips) {
        Json rows = Json::array(), arrays = Json::array();
        bool bad = false;
        for (std::size_t i = 0; i < s.pairs.size(); ++i) {
            std::vector<std::int32_t> frames;
            std::vector<std::uint32_t> ends, faces;
            double cut = 0.0, depth = 0.0;
            std::size_t most = 0;
            std::int32_t cut_at = 0, depth_at = 0;
            const poses::Pair& pair = s.pairs[i];
            for (std::size_t f = 0; f < clip.frames.size(); ++f) {
                const Touch& t = found[j + f][i];
                if (t.rows.empty()) continue;
                if (frames.empty()) cut_at = depth_at = clip.frames[f];
                frames.push_back(clip.frames[f]);
                for (const auto& [x, y] : t.rows) faces.push_back(s.parts[pair.a].faces[x]), faces.push_back(s.parts[pair.b].faces[y]);
                ends.push_back(static_cast<std::uint32_t>(faces.size() / 2));
                most = std::max(most, t.rows.size());
                if (t.cut > cut) cut = t.cut, cut_at = clip.frames[f];
                if (t.depth > depth) depth = t.depth, depth_at = clip.frames[f];
            }
            if (frames.empty()) continue;
            const bool clash = depth > deep || cut > long_cut;
            bad |= clash;
            Json row = {{"a", s.parts[pair.a].name}, {"b", s.parts[pair.b].name}, {"clash", clash}, {"frames", frames}, {"triangles", most}, {"cut_m", cut}, {"cut_at", cut_at}};
            row["depth_m"] = pair.depth && pair.a != pair.b ? Json(depth) : Json(nullptr);
            row["depth_at"] = depth_at;
            rows.push_back(std::move(row));
            arrays.push_back({{"a", s.parts[pair.a].name}, {"b", s.parts[pair.b].name}, {"frames", writer.put(frames)}, {"ends", writer.put(ends)}, {"faces", writer.put(faces)}});
        }
        j += clip.frames.size();
        clashes += bad;
        clips.push_back({{"name", clip.name}, {"frames", clip.frames.size()}, {"clash", bad}, {"pairs", std::move(rows)}});
        written.push_back({{"name", clip.name}, {"pairs", std::move(arrays)}});
    }
    const std::string bytes = writer.finish({{"schema", "uzasset.crossings/1"}, {"clips", std::move(written)}});
    fs::create_directories(out);
    const fs::path path = out / "crossings.uzsource";
    write_file(path, bytes.data(), bytes.size());
    Json report = head(operation, std::move(files));
    report["options"] = {{"reach_m", reach}, {"few", few}, {"deep_m", deep}, {"cut_m", long_cut}, {"threads", threads}};
    report["diagnostics_pass"] = clashes == 0;
    report["summary"] = {{"clips", std::move(clips)}, {"clips_with_a_clash", clashes}, {"frames", jobs.size()}, {"at_rest", std::move(rest)}};
    report["files"] = {"crossings.uzsource"};
    report["limitations"] = {"Two triangles that share a point do not count: points at one place must be one point.", "A depth is measured at the points of a part, not between them, and only where they hang on the cut.",
                             "What lies wholly inside another part without cutting it is not seen."};
    return {std::move(report), {path}, clashes == 0};
}

Result visible(const std::string& operation, const Json& p, const poses::Scene& s, Json files, const fs::path& out) {
    if (s.viewers.empty()) throw std::invalid_argument("poses: there is no viewer");
    const double offset = p.at("offset").get<double>(), reach = p.at("reach").get<double>(), lowest = p.at("lowest").get<double>(), hidden = p.at("hidden").get<double>();
    const auto threads = p.at("threads").get<unsigned>();
    const auto enough = p.at("enough").get<std::size_t>();
    std::vector<Vec3> directions;
    if (s.directions.empty()) {
        const auto count = p.at("rays").get<std::size_t>();
        for (std::size_t i = 0; i < count; ++i) {
            const double up = 1.0 - (1.0 - lowest) * (static_cast<double>(i) + 0.5) / static_cast<double>(count), turn = std::numbers::pi * (1.0 + std::sqrt(5.0)) * (static_cast<double>(i) + 0.5), side = std::sqrt(1.0 - up * up);
            directions.push_back({std::cos(turn) * side, std::sin(turn) * side, up});
        }
    } else {
        for (const Vec3& d : s.directions) directions.push_back(unit(d));
    }
    // Viewers with the same parts in the way share one tree.
    std::map<std::vector<std::size_t>, std::size_t> sets;
    std::vector<std::vector<std::uint32_t>> owner;  // of every triangle of a tree its part
    std::vector<TriangleTree> trees;
    std::vector<std::optional<std::size_t>> tree_of;
    for (const poses::Viewer& v : s.viewers) {
        if (v.blockers.empty()) { tree_of.emplace_back(); continue; }
        const auto [at, fresh] = sets.emplace(v.blockers, trees.size());
        if (fresh) {
            std::vector<std::uint32_t> faces, parts;
            std::vector<char> taken(s.triangles.size(), 0);
            for (const std::size_t b : v.blockers)
                for (const std::uint32_t f : s.parts[b].faces)
                    if (!taken[f]) taken[f] = 1, faces.push_back(f), parts.push_back(static_cast<std::uint32_t>(b));
            trees.emplace_back(triangles_of(s, faces), s.clips[0].positions.data());
            owner.push_back(std::move(parts));
        }
        tree_of.emplace_back(at->second);
    }
    struct Item { std::size_t viewer, first; };
    std::vector<Item> items;
    for (std::size_t v = 0; v < s.viewers.size(); ++v)
        for (std::size_t i = 0; i < s.viewers[v].count; i += s.per) items.push_back({v, s.viewers[v].first + i});
    const std::size_t asked = directions.size() * s.per;
    std::vector<std::size_t> best(items.size(), 0);
    std::vector<std::vector<std::uint32_t>> stopped(items.size(), std::vector<std::uint32_t>(s.parts.size(), 0));
    std::size_t rays = 0;
    for (const poses::Clip& clip : s.clips)
        for (std::size_t f = 0; f < clip.frames.size(); ++f) {
            const float* points = clip.positions.data() + f * s.points * 3;
            const double *at = clip.samples.data() + f * s.samples * 3, *normals = clip.normals.data() + f * s.samples * 3;
            poses::parallel(trees.size(), threads, [&](std::size_t i) { trees[i].fit(points); });
            std::vector<std::size_t> left;
            for (std::size_t i = 0; i < items.size(); ++i)
                if (!enough || best[i] < enough) left.push_back(i);
            rays += left.size() * asked;
            constexpr std::size_t batch = 64;
            poses::parallel((left.size() + batch - 1) / batch, threads, [&](std::size_t part) {
                for (std::size_t l = part * batch; l < std::min(left.size(), (part + 1) * batch); ++l) {
                    const Item& item = items[left[l]];
                    const auto& tree = tree_of[item.viewer];
                    std::size_t open = 0;
                    for (std::size_t k = item.first; k < item.first + s.per; ++k) {
                        const Vec3 n{normals[k * 3], normals[k * 3 + 1], normals[k * 3 + 2]}, start = add({at[k * 3], at[k * 3 + 1], at[k * 3 + 2]}, n, offset);
                        const Vec3 u = unit(cross(n, std::abs(n.x) < 0.8 ? Vec3{1, 0, 0} : Vec3{0, 1, 0})), w = cross(n, u);
                        for (const Vec3& d : directions) {
                            const Vec3 way = add(add(add({}, u, d.x), w, d.y), n, d.z);
                            const auto hit = tree ? trees[*tree].first(start, way, reach) : TriangleTree::Hit{};
                            if (hit.triangle == SIZE_MAX) ++open;
                            else ++stopped[left[l]][owner[*tree][hit.triangle]];
                        }
                    }
                    best[left[l]] = std::max(best[left[l]], open);
                }
            });
        }

    poses::Writer writer;
    Json viewers = Json::array(), written = Json::array(), names = Json::array();
    for (const poses::Part& part : s.parts) names.push_back(part.name);
    std::size_t item = 0, all_hidden = 0;
    for (const poses::Viewer& v : s.viewers) {
        const std::size_t count = v.count / s.per;
        std::vector<float> share(count);
        std::vector<std::int32_t> by(count, -1);
        std::vector<std::uint64_t> total(s.parts.size(), 0);
        std::size_t dark = 0;
        for (std::size_t i = 0; i < count; ++i, ++item) {
            share[i] = static_cast<float>(static_cast<double>(best[item]) / static_cast<double>(asked));
            dark += static_cast<double>(best[item]) / static_cast<double>(asked) <= hidden;
            const auto most = std::max_element(stopped[item].begin(), stopped[item].end());
            if (*most) by[i] = static_cast<std::int32_t>(most - stopped[item].begin());
            for (std::size_t k = 0; k < total.size(); ++k) total[k] += stopped[item][k];
        }
        all_hidden += dark;
        Json blockers = Json::array();
        for (const std::size_t b : v.blockers) blockers.push_back({{"part", s.parts[b].name}, {"rays", total[b]}});
        viewers.push_back({{"name", v.name}, {"results", count}, {"hidden", dark}, {"share", spread({share.begin(), share.end()})}, {"blockers", std::move(blockers)}});
        written.push_back({{"name", v.name}, {"share", writer.put(share)}, {"by", writer.put(by)}});
    }
    const std::string bytes = writer.finish({{"schema", "uzasset.visible/1"}, {"parts", std::move(names)}, {"viewers", std::move(written)}});
    fs::create_directories(out);
    const fs::path path = out / "visible.uzsource";
    write_file(path, bytes.data(), bytes.size());
    Json report = head(operation, std::move(files));
    report["options"] = {{"offset_m", offset}, {"reach_m", reach}, {"directions", directions.size()}, {"directions_of_the_document", !s.directions.empty()}, {"enough", enough}, {"hidden_at_most", hidden}, {"threads", threads}};
    report["diagnostics_pass"] = true;
    report["summary"] = {{"viewers", std::move(viewers)}, {"results", items.size()}, {"hidden", all_hidden}, {"rays", rays}};
    report["files"] = {"visible.uzsource"};
    report["limitations"] = {"A share is the greatest one of all frames.", "A card counts as solid: leave cards out of the parts that stand in the way."};
    return {std::move(report), {path}, true};
}

Result run_contacts(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder(operation, out);
    Json files = Json::array();
    const poses::Scene scene = poses::parse(read_source(sources.at("input"), "input", files));
    return operation == "geometry.crossings" ? crossings(operation, p, scene, std::move(files), out) : visible(operation, p, scene, std::move(files), out);
}

} // namespace

Family contacts_family() {
    const std::vector<std::string> notes = {"geometry", "diagnostic", "writes_outputs", "read_only_sources", "native_worker_process"};
    const auto threads = integer_parameter("threads", "--threads", 0, 1024, 0, "Worker threads; 0 uses every hardware thread");
    return {{{"geometry.crossings", 1, {"input"},
              {number_parameter("reach", "--reach", 0.0, 1e3, 0.15, "How far behind a surface a point is still looked for, in metres", true),
               integer_parameter("few", "--few", 1, 1000000, 3, "Parts that cross at rest already count only from this many new pairs of triangles on"),
               number_parameter("deep", "--deep", 0.0, 1e3, 0.01, "Deeper than this is a clash, in metres"),
               number_parameter("cut", "--cut", 0.0, 1e3, 0.03, "A cut longer than this is a clash, in metres"), threads},
              notes, true,
              "Which named parts of a posed mesh pass through each other or through themselves, over all frames of many clips: frames, length of the cut and depth, without what crosses at rest; the pairs of triangles as crossings.uzsource. A clash fails the check",
              {"uzsource"}},
             {"geometry.visible", 1, {"input"},
              {number_parameter("offset", "--offset", -10.0, 10.0, 0.001, "How far from its point a ray starts along the normal, in metres; below 0 behind the surface"),
               number_parameter("reach", "--reach", 0.0, 1e6, 10.0, "What is farther away does not stand in the way, in metres", true),
               integer_parameter("rays", "--rays", 1, 4096, 42, "Rays from every point, when the document gives no directions"),
               number_parameter("lowest", "--lowest", 0.0, 0.99, 0.05, "Height of the lowest ray over the surface, as a part of its length"),
               integer_parameter("enough", "--enough", 0, 1000000, 0, "A result that this many rays have left in one frame is not asked again; 0: every frame counts"),
               number_parameter("hidden", "--hidden", 0.0, 1.0, 0.0, "A share up to this is counted as hidden in the report"), threads},
              notes, true,
              "How much of the open each face or point sees, over all frames, and by name what stands in the way: the greatest share of its rays that get out and the part that stops most of them, as visible.uzsource",
              {"uzsource"}}},
            &run_contacts};
}

} // namespace uzasset::ops
