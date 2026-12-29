#pragma once
#include "uzasset/inspection.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace uzasset {

// A texture channel drawn under the UV layout in tile 0 (u, v in 0..1, v up like the canvas): 8-bit BGRA rows, top
// row first (image v = 1 at the top), width * height * 4 bytes. Borrowed like the mesh.
struct UvBackground {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> bgra;
    std::wstring label;   // shown in the status line, e.g. "base colour of material 0 (1024x1024)"
};

// The UV view without its window: what is shown, moved, picked and selected. uv_view.cpp paints it with GDI,
// uv_paint.cpp into memory. Borrowed inputs must remain alive and unchanged until the next set_mesh call.
struct UvCanvas {
    struct Point { double x{}, y{}; };

    const Mesh* mesh{};
    const InspectionReport* report{};
    const UvBackground* background{};
    std::optional<std::uint32_t> material;
    std::optional<std::size_t> selected;
    std::vector<std::size_t> visible;
    std::unordered_set<std::size_t> defects;
    double divisor{1}, center_x{0.5}, center_y{0.5}, scale{300};
    double pan_x{}, pan_y{};
    std::size_t limit{100000}; // faces, and overlap pairs, that are drawn
    bool limited{};
    std::size_t omitted{};
    int width{}, height{};  // of the drawing area in pixels, kept up to date by the window

    void set_mesh(const Mesh* source, const InspectionReport* inspected); // also clears background, material and selection
    void set_material(std::optional<std::uint32_t> only);
    void select(std::optional<std::size_t> face); // a face the mesh does not have clears the selection
    void fit();
    void pan(double dx, double dy);
    void zoom(Point at, double steps); // 1.2 times per step; `at` stays where it is
    std::optional<std::size_t> pick(Point at) const;
    std::optional<std::size_t> step(bool forward) const; // the next visible face, round and round; none when none is
    Point screen(Vec2 uv) const;
    bool drawn(std::size_t face) const; // has UVs to draw, in the chosen material
    std::wstring status() const;

private:
    void rebuild();
};

constexpr const wchar_t* kNoUvFaces = L"No UV faces in this material";

// Colours of the view, 0xRRGGBB.
constexpr std::uint32_t kUvGround = 0x1F2224, kUvChecker[2] = {0x2B2E30, 0x313436}, kUvTile = 0x666D70, kUvWire = 0xA4ACB1,
                        kUvDefect = 0xEE6667, kUvSelected = 0x3BDCCA, kUvText = 0xD8DDE0;

// The checker under the layout: how large a cell is and where it begins, bounded independently of zoom, coordinate
// magnitude and mesh size. None when the cells would be too small or too large to draw.
struct UvChecker { double x{}, y{}, step{}, unit{}; };
constexpr int kUvCheckerCells = 130; // per side
std::optional<UvChecker> uv_checker(const UvCanvas& canvas);

// Pixel of a canvas coordinate, within what GDI takes.
int uv_pixel(double value);

#ifndef _WIN32
// Paints the canvas without its text into width * height pixels, 0xFFRRGGBB, as uv_view.cpp paints it.
void paint_uv_canvas(const UvCanvas& canvas, std::vector<std::uint32_t>& pixels);
#endif

} // namespace uzasset
