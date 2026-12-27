// The .blend reader against what Blender itself said of one small file: fixtures/blend-read/experiment.blend, made by
// experiment.py beside it, and truth.json, written by the same run. Places of every kind of rotation, what is shown, bones,
// poses, curves, ranges, the domain of the normals. What the reader does not compute it has to refuse, not to guess.
#include "uzasset/blend_file.hpp"
#include "uzasset/blend_read.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <string>

using namespace uzasset;
using Json = nlohmann::json;
using blend::File;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

std::string bytes_of(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The largest difference of a matrix from the rows Blender gave
double apart(const fbx::Mat4& have, const Json& rows) {
    double most = 0;
    for (std::size_t r = 0; r < 4; ++r)
        for (std::size_t c = 0; c < 4; ++c) most = std::max(most, std::abs(have[r * 4 + c] - rows[r][c].get<double>()));
    return most;
}

template <class F>
std::string refusal(F&& f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

void places(const File& file, const std::filesystem::path& path, const Json& truth) {
    blend::ReadOptions still;  // several of the clips hold curves that are refused
    still.clips = false;
    const blend::ReadResult made = blend::read_scene(file, path, still);
    std::map<std::string, const blend::ObjectFacts*> objects;
    for (const auto& o : made.objects) objects[o.name] = &o;
    std::set<std::string> sockets;
    for (const auto& s : made.sockets) sockets.insert(s.name);
    check(sockets == std::set<std::string>{"S_bone", "S_relative"}, "the two sockets");
    for (const auto& [name, rows] : truth["places"].items()) {
        const auto at = objects.find(name);
        check(at != objects.end(), "the object " + name + " is there");
        if (at == objects.end()) continue;
        check(at->second->world.has_value() != sockets.contains(name), name + " has a place, or is a socket");
        if (!at->second->world) continue;
        const double d = apart(*at->second->world, rows);
        check(d <= 3e-6, "the place of " + name + ": " + std::to_string(d));
    }
    for (const auto& [name, v] : truth["visible"].items()) {
        check(objects.at(name)->shown == v[0].get<bool>(), name + " is shown as in Blender");
        check(objects.at(name)->rendered == !v[2].get<bool>(), name + " is rendered as in Blender");
    }
    check(made.scene.bones.size() == truth["bones"].size(), "the bones");
    // The rest of a bone is made rigid; the armature stands turned, with a scale, so only the heads are compared
    const Json& rig = truth["places"]["Rig"];
    for (const auto& b : made.scene.bones) {
        const Json& local = truth["bones"][b.name];
        for (std::size_t r = 0; r < 3; ++r) {
            double head = rig[r][3].get<double>();
            for (std::size_t k = 0; k < 3; ++k) head += rig[r][k].get<double>() * local[k][3].get<double>();
            check(std::abs(b.rest[r * 4 + 3] - head * made.unit) <= 3e-6, "the head of " + b.name);
        }
    }
    std::map<std::string, std::string> kinds;
    for (const auto& m : made.scene.meshes) kinds[m.node] = !m.corner_normals.empty() ? "corners" : !m.vertex_normals.empty() ? "points" : "none";
    for (const auto& [name, domain] : truth["normals"].items()) {
        const std::string want = domain == "POINT" ? "points" : "corners";
        if (name.starts_with("N_")) check(kinds[name] == want, "the normals of " + name + " lie on the " + want + ", not: " + kinds[name]);
    }
}

void motion(const File& file, const Json& truth) {
    for (const auto& [action, range] : truth["ranges"].items()) {
        std::array<double, 2> have{};
        const std::string why = refusal([&] { have = blend::action_range(file, action); });
        check(why.empty() && std::abs(have[0] - range[0].get<double>()) < 1e-6 && std::abs(have[1] - range[1].get<double>()) < 1e-6,
              "the range of " + action + ": " + std::to_string(have[0]) + " to " + std::to_string(have[1]) + " " + why);
    }
    const std::set<std::string> eased = {"I_BACK", "I_BOUNCE", "I_CIRC", "I_CUBIC", "I_ELASTIC", "I_EXPO", "I_QUAD", "I_QUART", "I_QUINT", "I_SINE"};
    for (const auto& [action, frames] : truth["curves"].items()) {
        double most = 0;
        const std::string why = refusal([&] {
            for (std::size_t f = 0; f < frames.size(); ++f) {
                for (const auto& b : blend::pose_at(file, action, static_cast<double>(f)))
                    if (b.bone == "root") {
                        most = std::max(most, std::abs(b.basis[3] - frames[f][0].get<double>()));
                        most = std::max(most, std::abs(b.basis[11] - frames[f][1].get<double>()));
                    }
                // The other actions do not move the rig: in the experiment it stood where the action before had left it.
                if (action == "F_object") most = std::max(most, std::abs(blend::rig_at(file, action, static_cast<double>(f))[3] - frames[f][2].get<double>()));
            }
        });
        if (eased.contains(action)) check(!why.empty(), action + " is refused");
        else check(why.empty() && most <= 3e-6, "the curve of " + action + ": " + std::to_string(most) + " " + why);
    }
    const std::set<std::string> computed = {"root", "FULL", "relative", "connected", "no_deform", "XYZ", "ZXY", "AXIS_ANGLE", "a\"b\\c"};
    const Json& poses = truth["poses"]["Pose"];
    for (std::size_t f = 0; f < poses.size(); ++f)
        for (const auto& b : blend::pose_at(file, "Pose", static_cast<double>(f))) {
            const double d = apart(b.matrix, poses[f].at(b.bone));
            if (computed.contains(b.bone)) check(b.unknown.empty(), b.bone + " is computed: " + b.unknown);
            if (b.unknown.empty()) check(d <= 1e-5, "the pose of " + b.bone + " in frame " + std::to_string(f) + ": " + std::to_string(d));
        }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::filesystem::path folder = argc > 1 ? argv[1] : "tests/fixtures/blend-read";
        const std::string bytes = bytes_of(folder / "experiment.blend");
        const Json truth = Json::parse(bytes_of(folder / "truth.json"));
        const File file(bytes);
        check(file.version() >= 503, "the version of Blender");
        places(file, folder / "experiment.blend", truth);
        motion(file, truth);
        check(!refusal([] { File("BLENDER-v402RENDH and more of it, enough for a head"); }).empty(), "an old file is refused");
        check(!refusal([] { File("no blend at all, only some text that is long enough"); }).empty(), "another file is refused");
        check(!refusal([&] { File(bytes.substr(0, bytes.size() / 2)); }).empty(), "half a file is refused");
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "blend_read_tests passed\n";
    return failures == 0 ? 0 : 1;
}
