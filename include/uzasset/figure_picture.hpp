#pragma once
// Pictures of a scene document on the processor, without a window: any pose, a camera with a lens, clay or the painted maps.
// The camera is the one of a photographer: a place, a target, a lens in millimetres on a sensor; or parallel, with a width in metres.
#include "uzasset/fbx_scene.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

// The scene in one pose: points and corner normals where the bones carry them. Named bones of `pose` get their place relative to the parent
// (rotation, translation); the others stay as in the clip, or at rest without one.
struct BonePlace {
    std::optional<fbx::Double3> translation;
    std::optional<fbx::Double4> rotation;  // x, y, z, w
};
struct FigurePose {
    std::string clip;  // empty: at rest
    std::uint32_t frame{};
    std::map<std::string, BonePlace> bones;
};
// Bone to world for each bone; throws std::invalid_argument on an unknown clip or bone or a frame past the end.
std::vector<fbx::Mat4> pose_bones(const fbx::Scene& scene, const FigurePose& pose);
// Meshes with a skin move with their weights, the others stay. Clips are kept, bones stay at rest: the result is a figure to look at or to measure.
fbx::Scene posed_scene(const fbx::Scene& scene, const std::vector<fbx::Mat4>& bones);

struct FigureCamera {
    std::string name;
    fbx::Double3 eye{}, right{1, 0, 0}, up{0, 0, 1}, back{0, -1, 0};  // back: from the scene to the camera
    bool parallel{};
    double lens{50}, sensor{36};  // millimetres; the sensor lies along the side `fit`
    double width{};               // parallel: metres along the side `fit`
    enum class Fit { longer, width, height } fit{Fit::longer};
    double shift_x{}, shift_y{};  // of the picture, in parts of the side `fit`; to the right and up
    std::uint32_t pixels_x{700}, pixels_y{700};
    double near_plane{0.01}, far_plane{0};  // metres along the view; far 0: none
    // studio: three lamps and a soft sky; rake: one low lamp from the side and a dark sky, for the form of a surface; flat: the same light from every
    // side, no lamp, nothing mirrored; unlit: the colour alone, as the map has it.
    enum class Light { studio, rake, flat, unlit } light{Light::studio};
    std::optional<fbx::Double3> key;  // toward the key lamp, in the world; none: over the left shoulder of the camera
    FigurePose pose;
};

struct FigureOptions {
    bool painted{};      // the maps and colours of the materials; otherwise clay
    bool directx{};      // green of the normal maps runs down
    std::uint32_t samples{2};  // per pixel and axis
    std::uint32_t dome{48};    // directions of the soft light, each with its own shadow
    bool round{};              // the shadows of the light from every side are worked out too: a camera with Light::flat needs them
    unsigned threads{4};
    std::array<std::uint8_t, 3> ground{46, 46, 46};
};

struct FigureImage {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;  // alpha: how much of the pixel the figure covers; the colour lies on the ground already
    std::uint64_t covered{};         // pixels with alpha from 128
    std::array<std::uint32_t, 4> box{};  // left, top, right, bottom of these, the last ones outside
};

// Draws one posed scene from many cameras; the shadows of the soft light are worked out once.
class FigureScene {
public:
    FigureScene(fbx::Scene posed, const std::filesystem::path& folder, const FigureOptions& options);  // folder: where the maps lie
    ~FigureScene();
    FigureImage draw(const FigureCamera& camera) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Work for `count` rows on `threads` threads; the result must not depend on their order.
void on_threads(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& work);

} // namespace uzasset
