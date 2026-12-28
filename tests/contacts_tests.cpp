// The tree of triangles against the plain search over all pairs, the reader of uzasset.poses/1, and with `--scene DIR` the document for contacts_tests.ps1.
#include "uzasset/poses.hpp"
#include "uzasset/triangle_tree.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>

using Json = nlohmann::json;
using uzasset::TriangleTree;
using uzasset::Vec3;

namespace {

int checks = 0;
void check(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error("failed: " + what);
    ++checks;
}

struct Body {
    std::vector<std::uint32_t> triangles;
    std::vector<float> points;
    Json parts = Json::array();

    void part(uzasset::poses::Writer& w, const char* name, const std::vector<std::array<float, 3>>& p, const std::vector<std::uint32_t>& t) {
        const auto base = static_cast<std::uint32_t>(points.size() / 3), face = static_cast<std::uint32_t>(triangles.size() / 3);
        for (const auto& q : p) points.insert(points.end(), q.begin(), q.end());
        for (const std::uint32_t i : t) triangles.push_back(base + i);
        std::vector<std::uint32_t> faces;
        for (std::uint32_t i = 0; i < t.size() / 3; ++i) faces.push_back(face + i);
        parts.push_back({{"name", name}, {"faces", w.put(faces)}});
    }
    void box(uzasset::poses::Writer& w, const char* name, std::array<float, 3> low, float s) {
        std::vector<std::array<float, 3>> p;
        for (int i = 0; i < 8; ++i) p.push_back({low[0] + s * float(i & 1), low[1] + s * float(i >> 1 & 1), low[2] + s * float(i >> 2)});
        part(w, name, p, {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5});
    }
};

// Points 0-7 the block (1 m), 8-15 the load (0.2 m, half a metre over it), 16-23 a peg that is in the block at rest already, 24-31 a sheet bent to a U.
std::string scene() {
    uzasset::poses::Writer w;
    Body b;
    b.box(w, "block", {-0.5f, -0.5f, 0.0f}, 1.0f);
    b.box(w, "load", {-0.1f, -0.1f, 1.5f}, 0.2f);
    b.box(w, "peg", {0.45f, 0.3f, 0.4f}, 0.1f);
    b.part(w, "sheet", {{3, 0, 0}, {4, 0, 0}, {3, 1, 0}, {4, 1, 0}, {4, 0, .3f}, {4, 1, .3f}, {3, 0, .3f}, {3, 1, .3f}}, {0, 1, 2, 1, 3, 2, 1, 4, 3, 3, 4, 5, 4, 6, 5, 5, 6, 7});
    const std::size_t points = b.points.size() / 3;
    std::vector<float> still, fault;
    for (int f = 0; f < 3; ++f) {
        std::vector<float> p = b.points;
        for (std::size_t i = 0; i < points; ++i) p[i * 3 + 1] += 0.1f * float(f);  // the whole of it walks: nothing moves against anything
        still.insert(still.end(), p.begin(), p.end());
        p = b.points;
        if (f == 1) {
            for (std::size_t i = 8; i < 16; ++i) p[i * 3 + 2] -= 0.55f;             // the load sinks 5 cm into the block
            p[30 * 3 + 2] = p[31 * 3 + 2] = -0.2f;                                  // the free end of the sheet goes through its other end
        }
        fault.insert(fault.end(), p.begin(), p.end());
    }
    const std::vector<std::int32_t> frames = {0, 2, 4};
    std::vector<float> samples, walked, normals;
    for (int f = 0; f < 3; ++f) {
        samples.insert(samples.end(), {0, 0, 1, 0.4f, 0.4f, 1});
        walked.insert(walked.end(), {0, 0.1f * float(f), 1, 0.4f, 0.4f + 0.1f * float(f), 1});
        normals.insert(normals.end(), {0, 0, 1, 0, 0, 1});
    }
    Json d = {{"schema", "uzasset.poses/1"}, {"units", "metres"}, {"name", "planted"}, {"points", points}, {"triangles", w.put(b.triangles)}, {"rest", w.put(b.points)}, {"parts", b.parts}};
    d["pairs"] = {{{"a", "block"}, {"b", "load"}}, {{"a", "block"}, {"b", "peg"}}, {{"a", "sheet"}, {"b", "sheet"}}};
    d["samples"] = 2;
    d["viewers"] = {{{"name", "top"}, {"first", 0}, {"count", 2}, {"blockers", {"load", "sheet"}}}};
    d["directions"] = w.put(std::vector<float>{0, 0, 1, 0.8f, 0, 0.6f});
    const Json s = w.put(samples), m = w.put(walked), n = w.put(normals);
    d["clips"] = {{{"name", "still"}, {"frames", w.put(frames)}, {"positions", w.put(still)}, {"samples", m}, {"normals", n}}, {{"name", "fault"}, {"frames", w.put(frames)}, {"positions", w.put(fault)}, {"samples", s}, {"normals", n}}};
    return w.finish(d);
}

void trees() {
    std::mt19937 random(7);
    std::uniform_real_distribution<float> at(-1, 1), little(-0.2f, 0.2f);
    std::vector<TriangleTree::Triangle> one, two;
    std::vector<float> points;
    const auto corner = [&](const std::array<float, 3>& c) { for (const float x : c) points.push_back(x + little(random)); return static_cast<std::uint32_t>(points.size() / 3 - 1); };
    for (int i = 0; i < 1600; ++i) {
        const std::array<float, 3> c = {at(random), at(random), at(random)};
        const std::uint32_t p = corner(c), q = corner(c), r = corner(c);
        (i % 2 ? one : two).push_back({p, q, r});
    }
    const TriangleTree a(one, points.data()), b(two, points.data());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> plain;
    for (std::uint32_t i = 0; i < one.size(); ++i)
        for (std::uint32_t j = 0; j < two.size(); ++j)
            if (!TriangleTree({one[i]}, points.data()).crossings(TriangleTree({two[j]}, points.data())).empty()) plain.emplace_back(i, j);
    check(plain.size() > 100, "enough pairs to be a trial");
    check(a.crossings(b) == plain, "the tree finds the pairs of the plain search");
    for (int k = 0; k < 200; ++k) {
        const Vec3 p{at(random), at(random), at(random)};
        double nearest = 1e9;
        for (const auto& t : one) nearest = std::min(nearest, TriangleTree({t}, points.data()).nearest(p, 1e9).distance);
        check(a.nearest(p, 1e9).distance == nearest, "the nearest triangle");
        const Vec3 d{0, 0, 1};
        double first = 1e9;
        for (const auto& t : one) if (const auto h = TriangleTree({t}, points.data()).first(p, d, 5); h.triangle != SIZE_MAX) first = std::min(first, h.t);
        const auto h = a.first(p, d, 5);
        check(h.triangle == SIZE_MAX ? first == 1e9 : h.t == first, "the first triangle on a ray");
    }
}

void refusals() {
    const std::string good = scene();
    check(uzasset::poses::parse(good).clips.size() == 2, "the document is read");
    const auto refused = [&](const std::string& what, const std::string& with) {
        std::string bad = good;
        const std::size_t i = bad.find(what);
        if (i == std::string::npos) throw std::runtime_error("the test looks for " + what);
        bad.replace(i, what.size(), with);
        try { (void)uzasset::poses::parse(bad); } catch (const std::exception&) { ++checks; return; }
        throw std::runtime_error("not refused: " + with);
    };
    refused("uzasset.poses/1", "uzasset.poses/9");
    refused("\"metres\"", "\"inches\"");
    refused("\"b\":\"peg\"", "\"b\":\"pig\"");
    refused("\"first\":0", "\"first\":1");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--scene") {
            const std::string bytes = scene();
            std::ofstream(std::filesystem::path(argv[2]) / "planted.uzsource", std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return 0;
        }
        trees();
        refusals();
        std::cout << "contacts_tests: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
