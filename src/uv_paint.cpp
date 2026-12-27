#include "uzasset/uv_canvas.hpp"

#include "uzasset/parallel.hpp"

#include <algorithm>
#include <cmath>
#include <future>
#include <thread>

// The UV canvas painted in memory with the rules of GDI, which uv_view.cpp paints it with: rectangles without their
// right and bottom edge, lines without their last pixel. The rows are shared out among threads.
namespace uzasset {
namespace {
constexpr std::uint32_t opaque = 0xFF000000;

struct Rows { // the rows top..bottom of the image
    std::uint32_t* pixels{};
    int width{}, top{}, bottom{};
    std::uint32_t* row(int y) const { return pixels + static_cast<std::ptrdiff_t>(y) * width; }
};

void fill(const Rows& to, int left, int top, int right, int bottom, std::uint32_t colour) {
    left = (std::max)(left, 0); right = (std::min)(right, to.width);
    if (left >= right) return;
    for (int y = (std::max)(top, to.top); y < (std::min)(bottom, to.bottom); ++y) std::fill(to.row(y) + left, to.row(y) + right, colour | opaque);
}

std::int64_t floor_div(std::int64_t a, std::int64_t b) { return a / b - (a % b < 0); }
std::int64_t ceil_div(std::int64_t a, std::int64_t b) { return -floor_div(-a, b); }

// Of the steps first..last along one axis, those that stay in low..high.
void clip(std::int64_t start, int direction, int low, int high, std::int64_t& first, std::int64_t& last) {
    first = (std::max)(first, direction > 0 ? low - start : start - high + 1);
    last = (std::min)(last, direction > 0 ? high - start : start - low + 1);
}

struct Pixel { int x{}, y{}; };

void line(const Rows& to, Pixel a, Pixel b, std::uint32_t colour) {
    const std::int64_t dx = std::abs(std::int64_t(b.x) - a.x), dy = std::abs(std::int64_t(b.y) - a.y);
    const int sx = b.x < a.x ? -1 : 1, sy = b.y < a.y ? -1 : 1;
    const bool wide = dx >= dy;
    const std::int64_t major = wide ? dx : dy, minor = wide ? dy : dx;
    if (major == 0) return;
    // After i steps along the major axis the line is (2 * minor * i + half) / (2 * major) along the other.
    const std::int64_t half = major - ((wide ? sy : sx) > 0 ? 1 : 0);
    std::int64_t first = 0, last = major;
    if (wide) clip(a.x, sx, 0, to.width, first, last);
    else clip(a.y, sy, to.top, to.bottom, first, last);
    std::int64_t from = 0, until = minor + 1; // the same for the other axis, turned back into steps
    if (wide) clip(a.y, sy, to.top, to.bottom, from, until);
    else clip(a.x, sx, 0, to.width, from, until);
    if (minor == 0) {
        if (from > 0 || until <= 0) return;
    } else {
        first = (std::max)(first, ceil_div(2 * major * from - half, 2 * minor));
        last = (std::min)(last, ceil_div(2 * major * until - half, 2 * minor));
    }
    if (first >= last) return;
    std::int64_t error = 2 * minor * first + half;
    const std::int64_t moved = error / (2 * major);
    error -= moved * 2 * major;
    const std::ptrdiff_t across = sx, down = static_cast<std::ptrdiff_t>(sy) * to.width;
    const std::ptrdiff_t along = wide ? across : down, aside = wide ? down : across;
    std::uint32_t* at = to.row(a.y + static_cast<int>(sy * (wide ? moved : first))) + a.x + sx * (wide ? first : moved);
    for (std::int64_t i = first; i < last; ++i, at += along) {
        *at = colour | opaque;
        error += 2 * minor;
        if (error >= 2 * major) { error -= 2 * major; at += aside; }
    }
}

// Three pixels wide, with round ends.
void thick(const Rows& to, Pixel a, Pixel b, std::uint32_t colour) {
    const double dx = double(b.x) - a.x, dy = double(b.y) - a.y, length = dx * dx + dy * dy;
    for (int y = (std::max)((std::min)(a.y, b.y) - 1, to.top); y <= (std::min)((std::max)(a.y, b.y) + 1, to.bottom - 1); ++y) {
        // Where the line crosses this row and its neighbours, one pixel more to each side.
        double low = (std::min)(a.x, b.x), high = (std::max)(a.x, b.x);
        if (dy != 0) {
            const double s = a.x + dx * std::clamp((y - 2 - a.y) / dy, 0.0, 1.0), t = a.x + dx * std::clamp((y + 2 - a.y) / dy, 0.0, 1.0);
            low = (std::min)(s, t); high = (std::max)(s, t);
        }
        std::uint32_t* const row = to.row(y);
        for (int x = (std::max)(static_cast<int>(low) - 2, 0); x <= (std::min)(static_cast<int>(high) + 2, to.width - 1); ++x) {
            const double t = length > 0 ? std::clamp(((x - a.x) * dx + (y - a.y) * dy) / length, 0.0, 1.0) : 0.0;
            const double ex = a.x + t * dx - x, ey = a.y + t * dy - y;
            if (ex * ex + ey * ey <= 1.5 * 1.5) row[x] = colour | opaque;
        }
    }
}

using Face = std::array<Pixel, 3>;

Face place(const UvCanvas& v, std::size_t index) {
    Face out;
    for (int k = 0; k < 3; ++k) { const auto p = v.screen((*v.mesh->triangles[index].uv)[k]); out[k] = {uv_pixel(p.x), uv_pixel(p.y)}; }
    return out;
}

void outline(const Rows& to, const Face& face, std::uint32_t colour) {
    const auto [low, high] = std::minmax({face[0].y, face[1].y, face[2].y});
    if (high < to.top || low >= to.bottom) return;
    for (int k = 0; k < 3; ++k) line(to, face[k], face[(k + 1) % 3], colour);
}

void ground(const UvCanvas& v, const Rows& to) {
    fill(to, 0, 0, v.width, v.height, kUvGround);
    if (const auto cells = uv_checker(v)) {
        for (int y = 0; y < kUvCheckerCells; ++y) {
            const auto low = v.screen({cells->x, cells->y + y * cells->step});
            if (low.y < -cells->unit * cells->step) break;
            const int top = uv_pixel(v.screen({cells->x, cells->y + (y + 1) * cells->step}).y), bottom = uv_pixel(low.y + 1);
            if (bottom <= to.top || top >= to.bottom) continue;
            for (int x = 0; x < kUvCheckerCells; ++x) {
                const double left = v.screen({cells->x + x * cells->step, 0}).x;
                if (left > v.width) break;
                fill(to, uv_pixel(left), top, uv_pixel(v.screen({cells->x + (x + 1) * cells->step, 0}).x + 1), bottom, kUvChecker[(x + y) & 1]);
            }
        }
    }
    const auto origin = v.screen({0, 0}), corner = v.screen({1, 1});
    const auto* image = v.background;
    if (image && image->width && image->height && image->bgra.size() == std::size_t(image->width) * image->height * 4 &&
        corner.x > origin.x && origin.y > corner.y) {
        const int left = uv_pixel(origin.x), top = uv_pixel(corner.y);
        const auto width = static_cast<std::int64_t>(std::clamp(corner.x - origin.x, 1.0, 1.0e6));
        const auto height = static_cast<std::int64_t>(std::clamp(origin.y - corner.y, 1.0, 1.0e6));
        const int from = (std::max)(left, 0), until = static_cast<int>((std::min<std::int64_t>)(left + width, v.width));
        std::vector<std::size_t> texel; // of each column: the one under the middle of the pixel
        for (int x = from; x < until; ++x) texel.push_back(static_cast<std::size_t>((2 * std::int64_t(x - left) + 1) * image->width / (2 * width)) * 4);
        for (int y = (std::max)(top, to.top); y < (std::min<std::int64_t>)(top + height, to.bottom); ++y) {
            const auto line_of = static_cast<std::size_t>((2 * std::int64_t(y - top) + 1) * image->height / (2 * height));
            const std::uint8_t* source = image->bgra.data() + line_of * image->width * 4;
            std::uint32_t* target = to.row(y) + from;
            for (const auto at : texel) *target++ = opaque | std::uint32_t(source[at + 2]) << 16 | std::uint32_t(source[at + 1]) << 8 | source[at];
        }
    }
    const int left = uv_pixel(origin.x), top = uv_pixel(corner.y), right = uv_pixel(corner.x) - 1, bottom = uv_pixel(origin.y) - 1;
    fill(to, left, top, right + 1, top + 1, kUvTile);
    fill(to, left, bottom, right + 1, bottom + 1, kUvTile);
    fill(to, left, top, left + 1, bottom + 1, kUvTile);
    fill(to, right, top, right + 1, bottom + 1, kUvTile);
}
} // namespace

void paint_uv_canvas(const UvCanvas& v, std::vector<std::uint32_t>& pixels) {
    const int width = (std::max)(v.width, 0), height = (std::max)(v.height, 0);
    pixels.resize(std::size_t(width) * height);
    if (!width || !height) return;
    const unsigned threads = v.visible.size() < 2000 ? 1 : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    const auto share = [threads](auto count, unsigned k) { return static_cast<decltype(count)>(std::uint64_t(count) * k / threads); };
    const auto each = [threads](auto work) { // work(0) .. work(threads - 1), one of them here
        std::vector<std::future<void>> others;
        for (unsigned k = 1; k < threads; ++k) others.push_back(beside(0, [&work, k] { work(k); }));
        work(0);
        for (auto& other : others) other.get();
    };
    // Which faces reach into the window, and where: worked out once, for the rows of every thread.
    struct Part { std::vector<Face> wire, defect; };
    std::vector<Part> parts(threads);
    each([&](unsigned k) {
        auto& part = parts[k];
        const auto until = share(v.visible.size(), k + 1);
        for (auto at = share(v.visible.size(), k); at < until; ++at) {
            const auto face = place(v, v.visible[at]);
            const auto [left, right] = std::minmax({face[0].x, face[1].x, face[2].x});
            const auto [top, bottom] = std::minmax({face[0].y, face[1].y, face[2].y});
            if (right < 0 || left >= width || bottom < 0 || top >= height) continue;
            (v.defects.contains(v.visible[at]) ? part.defect : part.wire).push_back(face);
        }
    });
    each([&](unsigned k) {
        const Rows rows{pixels.data(), width, share(height, k), share(height, k + 1)};
        ground(v, rows);
        for (const auto& part : parts) for (const auto& face : part.wire) outline(rows, face, kUvWire);
        for (const auto& part : parts) for (const auto& face : part.defect) outline(rows, face, kUvDefect);
        if (v.mesh && v.selected && *v.selected < v.mesh->triangles.size() && v.drawn(*v.selected)) {
            const auto face = place(v, *v.selected);
            for (int j = 0; j < 3; ++j) thick(rows, face[j], face[(j + 1) % 3], kUvSelected);
        }
    });
}
} // namespace uzasset
