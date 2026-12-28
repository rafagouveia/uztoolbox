#pragma once
#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "uzasset/blend_file.hpp"
#include "uzasset/fbx_scene.hpp"

// A .blend that Blender 5 saved, as a scene of uzasset.source: meshes in the world with their normals, UV layers, colours, material
// slots and weights, one skeleton at rest, and the actions sampled on every frame. What the numbers of the file mean was found by
// setting them in Blender and reading the saved files (docs/blend-import.md); nothing is evaluated that is not described there.
// What changes the result and is not understood is refused (std::runtime_error, "blend: ..."); what is left out is named in `notes`.
namespace uzasset::blend {

struct ReadOptions {
    bool visible_only = false;      // the meshes that the view layer shows and a render keeps; all, if that leaves none
    bool clips = true;
    std::vector<std::string> only;  // these clips; empty: every action
};

struct ObjectFacts {
    std::string name, type, parent, bone;  // type as Blender calls it: MESH, ARMATURE, EMPTY; bone: the object hangs from it
    std::optional<fbx::Mat4> world;        // none for what hangs from a bone
    bool shown{}, rendered{};
    std::map<std::string, std::string> texts;
};

struct Socket {  // An empty that hangs from a bone
    std::string name, bone;
    fbx::Mat4 local{};  // relative to the bone at rest, metres
};

struct PictureFacts {
    std::string name, file;  // the name of the image; the whole path, empty when it lies inside the .blend
    std::string given;       // the name in the scene
    bool found{};
    std::string packed;      // the bytes of a picture inside the .blend
};

struct ReadResult {
    fbx::Scene scene;
    std::string version;  // of Blender, "5.3"
    double unit{1};       // metres of one unit of the file
    std::vector<ObjectFacts> objects;
    std::vector<Socket> sockets;
    std::vector<PictureFacts> pictures;
    std::vector<std::string> notes;
};

// `path` is where the file lies: the pictures are named relative to its folder.
ReadResult read_scene(const File& file, const std::filesystem::path& path, const ReadOptions& options = {});

// The skeleton of the file in one frame of an action, bone to armature, in the units of the file.
struct BonePose {
    std::string bone;
    fbx::Mat4 matrix{}, basis{};  // to the armature; the bone's own motion
    std::string unknown;  // not empty: the bone inherits in a way that is not computed here, and what it depends on is not neutral
};
std::vector<BonePose> pose_at(const File& file, const std::string& action, double frame);
fbx::Mat4 rig_at(const File& file, const std::string& action, double frame);  // the armature in the world
std::array<double, 2> action_range(const File& file, const std::string& action);

}  // namespace uzasset::blend
