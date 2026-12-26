#include "uzasset/clay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>

namespace uzasset {
namespace {

using D3 = fbx::Double3;

D3 sub(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
D3 unit(const D3& a) {
    const double n = std::max(std::sqrt(dot(a, a)), 1e-20);
    return {a[0] / n, a[1] / n, a[2] / n};
}

struct Frame {
    D3 out, right, up;
};

Frame frame(const ClayView& v) {
    const double a = v.azimuth * std::numbers::pi / 180, e = v.elevation * std::numbers::pi / 180;
    Frame f{{std::sin(a) * std::cos(e), -std::cos(a) * std::cos(e), std::sin(e)}, {std::cos(a), std::sin(a), 0}, {}};
    f.up = cross(f.out, f.right);
    return f;
}

// Gaussian blur of a square field, mirrored at the border without repeating the outermost row.
std::vector<double> blur(const std::vector<double>& in, int side, double sigma) {
    const int radius = (static_cast<int>(std::lround(sigma * 8 + 1)) | 1) / 2;
    std::vector<double> k(static_cast<std::size_t>(radius) + 1);
    double sum = 0;
    for (int i = 0; i <= radius; ++i) sum += (i ? 2 : 1) * (k[i] = std::exp(-0.5 * i * i / (sigma * sigma)));
    for (double& w : k) w /= sum;
    const auto mirror = [side](int i) {
        if (side == 1) return 0;
        for (;;) {
            if (i < 0) i = -i;
            else if (i >= side) i = 2 * side - 2 - i;
            else return i;
        }
    };
    std::vector<double> mid(in.size()), out(in.size());
    std::vector<int> at(static_cast<std::size_t>(side + 2 * radius));
    for (int i = 0; i < side + 2 * radius; ++i) at[i] = mirror(i - radius);
    std::vector<double> line(at.size());
    for (int y = 0; y < side; ++y) {
        const double* row = in.data() + static_cast<std::size_t>(y) * side;
        for (std::size_t i = 0; i < at.size(); ++i) line[i] = row[at[i]];
        double* to = mid.data() + static_cast<std::size_t>(y) * side;
        for (int x = 0; x < side; ++x) to[x] = k[0] * line[x + radius];
        for (int r = 1; r <= radius; ++r) {
            const double w = k[r];
            const double *a = line.data() + radius - r, *b = line.data() + radius + r;
            for (int x = 0; x < side; ++x) to[x] += w * (a[x] + b[x]);
        }
    }
    for (int y = 0; y < side; ++y) {
        double* to = out.data() + static_cast<std::size_t>(y) * side;
        for (int r = 0; r <= radius; ++r) {
            const double w = k[r];
            const double* a = mid.data() + static_cast<std::size_t>(mirror(y - r)) * side;
            const double* b = mid.data() + static_cast<std::size_t>(mirror(y + r)) * side;
            if (r == 0)
                for (int x = 0; x < side; ++x) to[x] = w * a[x];
            else
                for (int x = 0; x < side; ++x) to[x] += w * (a[x] + b[x]);
        }
    }
    return out;
}

// Five by seven, a row per number, the left column in bit 4.
const std::map<char, std::array<std::uint8_t, 7>>& glyphs() {
    static const std::map<char, std::array<std::uint8_t, 7>> table = {
        {'A', {14, 17, 17, 31, 17, 17, 17}}, {'B', {30, 17, 17, 30, 17, 17, 30}}, {'C', {14, 17, 16, 16, 16, 17, 14}}, {'D', {30, 17, 17, 17, 17, 17, 30}},
        {'E', {31, 16, 16, 30, 16, 16, 31}}, {'F', {31, 16, 16, 30, 16, 16, 16}}, {'G', {14, 17, 16, 23, 17, 17, 15}}, {'H', {17, 17, 17, 31, 17, 17, 17}},
        {'I', {14, 4, 4, 4, 4, 4, 14}},      {'J', {7, 2, 2, 2, 2, 18, 12}},      {'K', {17, 18, 20, 24, 20, 18, 17}}, {'L', {16, 16, 16, 16, 16, 16, 31}},
        {'M', {17, 27, 21, 21, 17, 17, 17}}, {'N', {17, 25, 21, 19, 17, 17, 17}}, {'O', {14, 17, 17, 17, 17, 17, 14}}, {'P', {30, 17, 17, 30, 16, 16, 16}},
        {'Q', {14, 17, 17, 17, 21, 18, 13}}, {'R', {30, 17, 17, 30, 20, 18, 17}}, {'S', {15, 16, 16, 14, 1, 1, 30}},   {'T', {31, 4, 4, 4, 4, 4, 4}},
        {'U', {17, 17, 17, 17, 17, 17, 14}}, {'V', {17, 17, 17, 17, 17, 10, 4}},  {'W', {17, 17, 17, 21, 21, 27, 17}}, {'X', {17, 17, 10, 4, 10, 17, 17}},
        {'Y', {17, 17, 10, 4, 4, 4, 4}},     {'Z', {31, 1, 2, 4, 8, 16, 31}},     {'0', {14, 17, 19, 21, 25, 17, 14}}, {'1', {4, 12, 4, 4, 4, 4, 14}},
        {'2', {14, 17, 1, 6, 8, 16, 31}},    {'3', {30, 1, 1, 14, 1, 1, 30}},     {'4', {2, 6, 10, 18, 31, 2, 2}},     {'5', {31, 16, 30, 1, 1, 17, 14}},
        {'6', {14, 16, 16, 30, 17, 17, 14}}, {'7', {31, 1, 2, 4, 8, 8, 8}},       {'8', {14, 17, 17, 14, 17, 17, 14}}, {'9', {14, 17, 17, 15, 1, 1, 14}},
        {'-', {0, 0, 0, 31, 0, 0, 0}},       {'_', {0, 0, 0, 0, 0, 0, 31}},       {'.', {0, 0, 0, 0, 0, 12, 12}},      {':', {0, 12, 12, 0, 12, 12, 0}},
        {'+', {0, 4, 4, 31, 4, 4, 0}},       {'/', {1, 1, 2, 4, 8, 16, 16}},      {'(', {2, 4, 8, 8, 8, 4, 2}},        {')', {8, 4, 2, 2, 2, 4, 8}}};
    return table;
}

} // namespace

ClayModel::ClayModel(const fbx::Scene& scene) {
    for (const fbx::Mesh& mesh : scene.meshes) {
        const auto base = static_cast<std::uint32_t>(points_.size());
        points_.insert(points_.end(), mesh.positions.begin(), mesh.positions.end());
        for (std::size_t f = 0; f < mesh.face_count(); ++f) {
            const std::uint32_t first = mesh.face_offsets[f], end = mesh.face_offsets[f + 1];
            for (std::uint32_t c = first + 2; c < end; ++c) {
                triangles_.push_back({base + mesh.corners[first], base + mesh.corners[c - 1], base + mesh.corners[c]});
                real_edges_.push_back(static_cast<std::uint8_t>(1 | (c + 1 == end ? 2 : 0) | (c == first + 2 ? 4 : 0)));
            }
        }
    }
    if (triangles_.empty()) throw std::invalid_argument("the document has no face to draw");
    // Points at one place share one normal, so that a seam of the UV does not show as an edge of the form.
    std::vector<std::uint32_t> order(points_.size()), place(points_.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return points_[a] < points_[b]; });
    std::uint32_t places = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (i && points_[order[i]] != points_[order[i - 1]]) ++places;
        place[order[i]] = places;
    }
    std::vector<D3> sum(static_cast<std::size_t>(places) + 1);
    for (const auto& t : triangles_) {
        const D3 n = cross(sub(points_[t[1]], points_[t[0]]), sub(points_[t[2]], points_[t[0]]));
        for (const std::uint32_t v : t)
            for (int k = 0; k < 3; ++k) sum[place[v]][k] += n[k];
    }
    normals_.resize(points_.size());
    for (std::size_t i = 0; i < points_.size(); ++i) normals_[i] = unit(sum[place[i]]);
}

std::vector<ClayView> ClayModel::sides() const {
    D3 lo = points_[triangles_[0][0]], hi = lo;
    for (const auto& t : triangles_)
        for (const std::uint32_t v : t)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], points_[v][k]), hi[k] = std::max(hi[k], points_[v][k]);
    const D3 middle{(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    const double width = std::max(1.06 * std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}), 1e-6);
    return {{"front", 0, 0, middle, width}, {"left", 90, 0, middle, width}, {"back", 180, 0, middle, width}, {"right", 270, 0, middle, width}};
}

ClayImage ClayModel::draw(const ClayView& view, const ClayOptions& o) const {
    if (!(view.width > 0) || !std::isfinite(view.width)) throw std::invalid_argument("view " + view.name + ": the width must be above 0");
    const int side = static_cast<int>(o.size), S = static_cast<int>(o.size * o.samples);
    const Frame w = frame(view);
    const double k = S / view.width;
    std::vector<D3> q(points_.size());
    for (std::size_t i = 0; i < points_.size(); ++i) {
        const D3 d = sub(points_[i], view.at);
        q[i] = {S / 2.0 + dot(d, w.right) * k, S / 2.0 - dot(d, w.up) * k, dot(d, w.out)};
    }
    const std::size_t cells = static_cast<std::size_t>(S) * S;
    std::vector<std::int32_t> face(cells, -1);
    std::vector<float> bu(cells), bw(cells);
    std::vector<double> deep(cells, -1e9);
    for (std::size_t t = 0; t < triangles_.size(); ++t) {
        const D3 &a = q[triangles_[t][0]], &b = q[triangles_[t][1]], &c = q[triangles_[t][2]];
        const double d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
        if (std::abs(d) < 1e-14) continue;
        const double x_low = std::min({a[0], b[0], c[0]}), x_high = std::max({a[0], b[0], c[0]});
        const double y_low = std::min({a[1], b[1], c[1]}), y_high = std::max({a[1], b[1], c[1]});
        if (x_high < 0 || y_high < 0 || x_low > S || y_low > S) continue;
        const int x0 = static_cast<int>(std::max(std::ceil(x_low - .5), 0.0)), x1 = static_cast<int>(std::min(std::floor(x_high - .5), S - 1.0));
        const int y0 = static_cast<int>(std::max(std::ceil(y_low - .5), 0.0)), y1 = static_cast<int>(std::min(std::floor(y_high - .5), S - 1.0));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double u = ((b[1] - c[1]) * (x + .5 - c[0]) + (c[0] - b[0]) * (y + .5 - c[1])) / d;
                const double v = ((c[1] - a[1]) * (x + .5 - c[0]) + (a[0] - c[0]) * (y + .5 - c[1])) / d;
                if (u < -1e-6 || v < -1e-6 || u + v > 1 + 1e-6) continue;
                const double h = u * a[2] + v * b[2] + (1 - u - v) * c[2];
                const std::size_t at = static_cast<std::size_t>(y) * S + x;
                if (h > deep[at]) deep[at] = h, face[at] = static_cast<std::int32_t>(t), bu[at] = static_cast<float>(u), bw[at] = static_cast<float>(v);
            }
    }

    // The shade of the hollows is worked out on the pixels, from the mean depth of what each of them shows.
    const std::size_t pixels = static_cast<std::size_t>(side) * side;
    const int n = static_cast<int>(o.samples);
    std::vector<double> depth(pixels), on(pixels), shade(pixels);
    double lowest = std::numeric_limits<double>::infinity();
    ClayImage image{o.size, o.size, std::vector<std::uint8_t>(pixels * 3, 46), 0};
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            double sum = 0;
            int count = 0;
            for (int i = 0; i < n * n; ++i) {
                const std::size_t at = static_cast<std::size_t>(y * n + i / n) * S + x * n + i % n;
                if (face[at] >= 0) sum += deep[at], ++count;
            }
            if (!count) continue;
            const std::size_t p = static_cast<std::size_t>(y) * side + x;
            depth[p] = sum / count, on[p] = 1, ++image.covered;
            lowest = std::min(lowest, depth[p]);
        }
    if (image.covered) {
        const double pixels_per_metre = side / view.width;
        for (const double r : {3.0, 9.0, 27.0}) {
            const std::vector<double> near = blur(depth, side, r), share = blur(on, side, r);
            for (std::size_t p = 0; p < pixels; ++p) {
                const double flat = on[p] > 0 ? depth[p] : lowest;
                shade[p] += std::clamp((near[p] / std::max(share[p], 1e-6) - flat) * pixels_per_metre / r, -.6, .9);
            }
        }
    }

    const auto lamp = [&](double x, double y, double z) {
        return unit({x * w.right[0] + y * w.up[0] + z * w.out[0], x * w.right[1] + y * w.up[1] + z * w.out[1], x * w.right[2] + y * w.up[2] + z * w.out[2]});
    };
    const D3 key = lamp(-.55, .75, .55), fill = lamp(.8, .1, .6), ahead = lamp(0, .2, 1);
    const D3 clay{205, 200, 196}, red{225, 60, 50};
    for (std::size_t p = 0; p < pixels; ++p) {
        if (!(on[p] > 0)) continue;
        D3 sum{};
        const std::size_t y = p / side, x = p % side;
        for (int i = 0; i < n * n; ++i) {
            const std::size_t at = (y * n + i / n) * S + x * n + i % n;
            if (face[at] < 0) {
                for (double& c : sum) c += 46;
                continue;
            }
            const auto& t = triangles_[static_cast<std::size_t>(face[at])];
            const double b[3] = {bu[at], bw[at], 1.0 - bu[at] - bw[at]};
            D3 normal{};
            for (int c = 0; c < 3; ++c)
                for (int a = 0; a < 3; ++a) normal[a] += b[c] * normals_[t[c]][a];
            normal = unit(normal);
            const double rim = 1 - std::abs(dot(normal, w.out));
            double light = .16 + .62 * std::max(dot(normal, key), 0.0) + .20 * std::max(dot(normal, fill), 0.0) + .10 * std::max(dot(normal, ahead), 0.0) + .10 * rim * rim * rim;
            light *= 1 - .28 * std::clamp(shade[p], -.35, 1.6);
            double tone = std::pow(std::clamp(light, 0.0, 1.25), .8);
            const D3 &pa = q[t[0]], &pb = q[t[1]], &pc = q[t[2]];
            const double area = (pb[0] - pa[0]) * (pc[1] - pa[1]) - (pb[1] - pa[1]) * (pc[0] - pa[0]);  // below 0: seen from the front, since the rows of a picture run down
            if (o.edges) {
                const D3* corner[3] = {&pa, &pb, &pc};
                for (int c = 0; c < 3; ++c) {
                    if (!(real_edges_[static_cast<std::size_t>(face[at])] >> c & 1)) continue;
                    const D3 &from = *corner[(c + 1) % 3], &to = *corner[(c + 2) % 3];
                    const double length = std::max(std::hypot(to[0] - from[0], to[1] - from[1]), 1e-9);
                    if (b[c] * std::abs(area) / length < .55 * n) {
                        tone *= .4;
                        break;
                    }
                }
            }
            const D3& colour = o.backs && area > 0 ? red : clay;
            for (int a = 0; a < 3; ++a) sum[a] += std::clamp((o.backs && area > 0 ? .4 + .5 * std::abs(dot(normal, w.out)) : tone) * colour[a], 0.0, 255.0);
        }
        for (int a = 0; a < 3; ++a) image.rgb[p * 3 + a] = static_cast<std::uint8_t>(sum[a] / (n * n));
    }

    if (o.grid > 0) {
        const double scale = side / view.width;
        const auto line = [&](int at, bool column) {
            for (int i = 0; i < side; ++i) {
                std::uint8_t* c = image.rgb.data() + 3 * (column ? static_cast<std::size_t>(i) * side + at : static_cast<std::size_t>(at) * side + i);
                c[0] = 60, c[1] = 140, c[2] = 200;
            }
        };
        const std::uint32_t letters = std::max(1u, o.size / 700);
        for (const bool column : {true, false}) {
            const D3& axis = column ? w.right : w.up;
            int a = 0;
            for (int i = 1; i < 3; ++i)
                if (std::abs(axis[i]) > std::abs(axis[a])) a = i;
            if (std::abs(axis[a]) < .999) continue;
            const double low = std::ceil((view.at[a] - view.width / 2) / o.grid), high = std::floor((view.at[a] + view.width / 2) / o.grid);
            if (high - low > side / 4.0) throw std::invalid_argument("view " + view.name + ": the ruler lines lie closer than four pixels");
            for (double i = low; i <= high; ++i) {
                const double d = (i * o.grid - view.at[a]) * axis[a] * scale;
                const int at = static_cast<int>(std::lround(column ? side / 2.0 + d : side / 2.0 - d));
                if (at < 0 || at >= side) continue;
                line(at, column);
                char text[40];
                std::snprintf(text, sizeof text, "%c%.*f", "XYZ"[a], o.grid < .01 ? 3 : 2, i * o.grid + 0.0);
                const auto high_letters = static_cast<std::uint32_t>(9 * letters);
                clay_label(image, text, column ? at + 2 : 2, column ? o.size - high_letters : static_cast<std::uint32_t>(std::max(at - static_cast<int>(high_letters), 0)), letters, {255, 220, 120});
            }
        }
    }
    return image;
}

ClayImage clay_sheet(const std::vector<ClayImage>& pictures, std::uint32_t columns) {
    if (pictures.empty() || !columns) throw std::invalid_argument("a sheet needs a picture and a column");
    const std::uint32_t w = pictures[0].width, h = pictures[0].height, across = std::min<std::uint32_t>(columns, static_cast<std::uint32_t>(pictures.size()));
    const auto rows = static_cast<std::uint32_t>((pictures.size() + across - 1) / across);
    ClayImage sheet{w * across, h * rows, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * across * h * rows * 3), 0};
    for (std::size_t i = 0; i < pictures.size(); ++i) {
        const ClayImage& p = pictures[i];
        if (p.width != w || p.height != h) throw std::invalid_argument("the pictures of a sheet must have one size");
        for (std::uint32_t y = 0; y < h; ++y)
            std::copy_n(p.rgb.data() + static_cast<std::size_t>(y) * w * 3, static_cast<std::size_t>(w) * 3,
                        sheet.rgb.data() + (static_cast<std::size_t>(i / across * h + y) * sheet.width + i % across * w) * 3);
        sheet.covered += p.covered;
    }
    return sheet;
}

void clay_label(ClayImage& picture, const std::string& text, std::uint32_t x, std::uint32_t y, std::uint32_t scale, std::array<std::uint8_t, 3> color) {
    const auto put = [&](std::int64_t px, std::int64_t py, const std::array<std::uint8_t, 3>& c) {
        if (px < 0 || py < 0 || px >= picture.width || py >= picture.height) return;
        std::copy(c.begin(), c.end(), picture.rgb.begin() + static_cast<std::ptrdiff_t>((py * picture.width + px) * 3));
    };
    for (const bool shadow : {true, false}) {  // a dark rim first, so that a word can be read on clay and on the ground
        std::int64_t left = x;
        for (char ch : text) {
            if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
            if (const auto found = glyphs().find(ch); found != glyphs().end())
                for (int row = 0; row < 7; ++row)
                    for (int column = 0; column < 5; ++column)
                        if (found->second[row] >> (4 - column) & 1) {
                            const std::int64_t s = scale, rim = shadow ? 1 : 0;
                            for (std::int64_t py = row * s - rim; py < (row + 1) * s + rim; ++py)
                                for (std::int64_t px = column * s - rim; px < (column + 1) * s + rim; ++px)
                                    put(left + px, y + py, shadow ? std::array<std::uint8_t, 3>{0, 0, 0} : color);
                        }
            left += 6 * static_cast<std::int64_t>(scale);
        }
    }
}

} // namespace uzasset
