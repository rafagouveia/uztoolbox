// The UV view without a window: what it shows, moves, picks and steps through, and on Linux the picture it paints.
#include "uzasset/uv_canvas.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace uzasset;

namespace {
int checks = 0;
void check(bool value, const char* what) {
    if (!value) throw std::runtime_error(what);
    ++checks;
}

Triangle triangle(std::array<Vec2, 3> uv, std::uint32_t material = 0) {
    Triangle t{};
    t.positions = {Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{0, 1, 0}};
    t.uv = uv;
    t.material_domain = material;
    return t;
}
Triangle at(double u, std::uint32_t material = 0) { return triangle({Vec2{u, 0}, Vec2{u + 1, 0}, Vec2{u, 1}}, material); }

UvCanvas canvas(const Mesh& mesh, const InspectionReport* report = nullptr) {
    UvCanvas view;
    view.width = 640;
    view.height = 480;
    view.set_mesh(&mesh, report);
    view.fit();
    return view;
}

void selection() {
    Mesh mesh;
    mesh.triangles = {at(0), at(2, 7), at(4, 7)};
    InspectionReport report;
    FaceDiagnostic bad;
    bad.triangle = 1;
    bad.material_domain = 7;
    bad.issues = {"synthetic diagnostic"};
    report.faces.push_back(bad);
    auto view = canvas(mesh, &report);
    check(!view.selected && view.visible.size() == 3 && view.defects.contains(1), "a new mesh shows every face, marks the findings and selects none");
    view.set_material(7);
    check(view.visible.size() == 2 && !view.drawn(0) && view.drawn(1), "a material shows its own faces only");
    check(view.step(true) == 1u, "the first step goes to the first of them, by its own number");
    view.select(1);
    check(view.step(true) == 2u && view.step(false) == 2u, "steps go round");
    view.select(2);
    check(view.step(true) == 1u, "in both directions");
    view.set_material(0);
    check(!view.selected, "another material clears a selection it does not have");
    view.select(99999);
    check(!view.selected, "a face that does not exist cannot be selected");
    view.set_material(5);
    check(view.visible.empty() && !view.step(true), "a material without faces has nothing to step to");
    view.limit = 2;
    view.set_mesh(&mesh, nullptr);
    check(view.limited && view.visible.size() == 2 && !view.material, "faces beyond the limit are left out, and the canvas knows");
    view.set_mesh(nullptr, nullptr);
    view.fit();
    check(view.visible.empty() && !view.pick({320, 240}), "no mesh, nothing to pick");
}

void movement() {
    Mesh mesh;
    mesh.triangles = {at(0)};
    auto view = canvas(mesh);
    const auto low = view.screen({0, 0}), high = view.screen({1, 1});
    check(low.x < high.x && low.y > high.y, "u grows to the right and v upwards");
    check(low.x >= 0 && high.y >= 0 && high.x <= 640 && low.y <= 480, "a fitted layout is inside the view");
    const auto inside = view.screen({.2, .2});
    check(view.pick(inside) == 0u && !view.pick(view.screen({.9, .9})), "a face is picked where it is, not beside it");
    view.zoom(inside, 3);
    const auto still = view.screen({.2, .2});
    check(std::abs(still.x - inside.x) < 1e-6 && std::abs(still.y - inside.y) < 1e-6, "zooming keeps what is under the pointer");
    check(view.screen({1, 0}).x - view.screen({0, 0}).x > 1.7 * (high.x - low.x), "and makes the rest larger");
    view.pan(30, -20);
    const auto moved = view.screen({.2, .2});
    check(std::abs(moved.x - still.x - 30) < 1e-6 && std::abs(moved.y - still.y + 20) < 1e-6, "panning moves by pixels");
    view.fit();
    check(std::abs(view.screen({0, 0}).x - low.x) < 1e-6, "fitting brings it back");
    check(uv_pixel(1e300) > 0 && uv_pixel(-1e300) < 0 && uv_pixel(1e300) < std::numeric_limits<int>::max(), "far away is still a pixel");
}

#ifndef _WIN32
std::size_t count(const std::vector<std::uint32_t>& pixels, std::uint32_t rgb) {
    return static_cast<std::size_t>(std::count(pixels.begin(), pixels.end(), 0xFF000000u | rgb));
}

void picture() {
    std::vector<std::uint32_t> pixels;
    Mesh mesh;
    mesh.triangles = {at(0), at(2, 7), at(4, 7)};
    InspectionReport report;
    FaceDiagnostic bad;
    bad.triangle = 1;
    bad.issues = {"synthetic diagnostic"};
    report.faces.push_back(bad);
    auto view = canvas(mesh, &report);
    view.select(2);
    paint_uv_canvas(view, pixels);
    check(pixels.size() == 640u * 480u, "every pixel is painted");
    check(count(pixels, kUvSelected) > 100 && count(pixels, kUvDefect) > 50 && count(pixels, kUvWire) > 50, "selection, finding and wire have their colours");
    check(count(pixels, kUvChecker[0]) + count(pixels, kUvChecker[1]) > 1000, "the checker is under them");

    // Two by two texels: red and green over blue and white, on the tile from x 120 to 520 and y 40 to 440.
    Mesh unit;
    unit.triangles = {at(0)};
    view = canvas(unit);
    UvBackground background{2, 2, {0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255}, L"texture"};
    view.background = &background;
    paint_uv_canvas(view, pixels);
    const auto rgb = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * 640 + static_cast<std::size_t>(x)] & 0xFFFFFF; };
    check(rgb(200, 200) == 0xFF0000 && rgb(400, 160) == 0x00FF00 && rgb(200, 360) == 0x0000FF && rgb(400, 360) == 0xFFFFFF, "the first row of a texture is at v = 1");
    check(rgb(60, 240) == kUvChecker[0] || rgb(60, 240) == kUvChecker[1], "it covers the first tile only");
    view.set_mesh(&unit, nullptr);
    check(!view.background, "a new mesh does not keep the old texture");

    const double most = std::numeric_limits<double>::max();
    Mesh huge;
    huge.triangles = {triangle({Vec2{-most, -most}, Vec2{most, -most}, Vec2{0, most}})};
    view = canvas(huge);
    view.select(0);
    paint_uv_canvas(view, pixels);
    check(count(pixels, kUvSelected) > 100, "the largest coordinates there are fit and are drawn");

    // Painted in parallel, the picture is the same every time, at any size.
    Mesh many;
    for (int i = 0; i < 60000; ++i) {
        const double x = i % 300 / 300., y = i / 300 / 200.;
        many.triangles.push_back(triangle({Vec2{x, y}, Vec2{x + .004, y}, Vec2{x, y + .006}}));
    }
    view = canvas(many);
    paint_uv_canvas(view, pixels);
    for (int again = 0; again < 5; ++again) {
        std::vector<std::uint32_t> other;
        paint_uv_canvas(view, other);
        if (other != pixels) throw std::runtime_error("two pictures of the same view differ");
    }
    check(count(pixels, kUvWire) > 1000, "many faces are drawn");
    for (const auto& [width, height] : {std::pair{0, 0}, {1, 1}, {3, 700}, {2000, 2}}) {
        view.width = width;
        view.height = height;
        paint_uv_canvas(view, pixels);
        if (pixels.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) throw std::runtime_error("a picture has the wrong size");
    }
}
#endif
} // namespace

int main() {
    try {
        selection();
        movement();
#ifndef _WIN32
        picture();
#endif
        std::cout << "uv_canvas_tests: " << checks << " assertions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "uv_canvas_tests: " << error.what() << '\n';
        return 1;
    }
}
