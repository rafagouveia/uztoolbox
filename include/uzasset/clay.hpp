#pragma once
// Pictures of a form in plain clay, drawn on the processor from fixed cameras: to judge a form, or the same form before and
// after an edit. Parallel projection; metres, +Z up, the front toward -Y (the frame of the source document).
#include "uzasset/fbx_scene.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace uzasset {

// Azimuth 0 looks at the front (-Y), 90 at the left side of the figure (+X), 180 at its back; elevation 90 looks down.
struct ClayView {
    std::string name;
    double azimuth{}, elevation{};
    std::array<double, 3> at{};  // the middle of the picture
    double width{1};             // metres across the picture
};

struct ClayOptions {
    std::uint32_t size{700};   // pixels, the side of a picture
    std::uint32_t samples{2};  // per pixel and axis
    double grid{};             // metres between the ruler lines; 0: none. Only on axes that lie in the picture
    bool edges{};              // the edges of the polygons
    bool backs{};              // a face seen from its back is red
};

struct ClayImage {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgb;
    std::size_t covered{};  // pixels that show the form
};

// All meshes of the scene as one form. Normals are made from the faces, by area, and shared by points at one place; the
// normals of the document are not asked, so what is seen is the form alone. The light is a key from above on the left, a
// fill, a little light from behind, and the shade of hollows out of the depths of the picture.
class ClayModel {
public:
    explicit ClayModel(const fbx::Scene& scene);
    ClayImage draw(const ClayView& view, const ClayOptions& options) const;
    // The four sides of the whole figure, one scale.
    std::vector<ClayView> sides() const;

private:
    std::vector<fbx::Double3> points_, normals_;
    std::vector<std::array<std::uint32_t, 3>> triangles_;
    std::vector<std::uint8_t> real_edges_;  // bit i: the edge opposite corner i is an edge of the polygon
};

// Pictures of one size in rows of `columns`, and a word in the upper left corner of a picture (A to Z, 0 to 9, a few signs).
ClayImage clay_sheet(const std::vector<ClayImage>& pictures, std::uint32_t columns);
void clay_label(ClayImage& picture, const std::string& text, std::uint32_t x, std::uint32_t y, std::uint32_t scale, std::array<std::uint8_t, 3> color);

} // namespace uzasset
