// The riding ground without a window: keys go in, and what was drawn comes out, to be measured and looked at.
//   rein_probe <Races/Animations> <folder of the scripts> <figure.glb> <choice=name[,choice=name]> <out> <every> "<seconds> <key> <key>; <seconds>; ..."
// <out>.json: the meshes, and of each tick what the script told and how each side was held; <out>.bin: vertices, corners and the matrices of each <every>th tick.
// Without keys it runs until the script tells the fact "done".
#include "../src/play.hpp"
#include "../src/hang.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

using namespace catalog;
using json = nlohmann::json;
namespace {
std::ofstream raw;
template <class T> json put(const std::vector<T>& all) {
    const auto at = static_cast<std::size_t>(raw.tellp());
    raw.write(reinterpret_cast<const char*>(all.data()), static_cast<std::streamsize>(all.size() * sizeof(T)));
    return json::array({at, all.size(), sizeof(T)});
}
json of(const Vec3& p) { return json::array({p.x, p.y, p.z}); }
std::vector<std::string> split(const std::string& text, char at) {
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string s; std::getline(in, s, at);) out.push_back(s);
    return out;
}

void run(int argc, char** argv) {
    const std::filesystem::path animations = argv[1], scripts = argv[2];
    const std::string out = argv[5];
    const int every = std::stoi(argv[6]);
    raw.open(out + ".bin", std::ios::binary);
    const auto moves = load_moves(animations);
    const auto got = load_figure(argv[3]);
    got.model->name = "horse";
    if (std::getenv("REIN_PROBE_STIFF") && got.model->hang) {   // what hangs as the clips have it, to lay beside; the tongues hang on the rein, which no clip has
        auto only = *got.model->hang;
        for (auto& set : only.sets) std::erase_if(set.swings, [&](const HangModel::Swing& w) { return !got.model->model.nodes[w.node].name.starts_with("hang_tongue"); });
        got.model->hang = std::make_shared<const HangModel>(std::move(only));
    }
    json j{{"body", put(moves.body.vertices)}, {"body_corners", put(moves.body.indices)}, {"figure", put(got.mesh.vertices)}, {"figure_corners", put(got.mesh.indices)}, {"rein", !!got.model->rein}};
    for (const auto& b : got.model->bones) j["bones"].push_back(got.model->model.nodes[b.node].name);
    for (const auto& p : got.mesh.parts) j["parts"].push_back(json::array({p.first, p.count, p.choice, p.label, p.by_default, p.strands, p.material}));
    Game g(moves.skeleton, moves.moves, scripts, std::filesystem::path(out + "-tuning.json"));
    g.read_instead("Riding/riding.json", std::filesystem::absolute(animations / "Riding/riding.json"));
    g.set_ground("world_riding");
    g.set_figure(got.model);
    for (const auto& pair : split(argv[4], ',')) if (const auto k = pair.find('='); k != pair.npos) g.figures().at("horse").worn[pair.substr(0, k)] = pair.substr(k + 1);
    std::vector<std::pair<int, Input>> todo;
    if (argc > 7) for (const auto& part : split(argv[7], ';')) {
        std::istringstream in(part);
        float seconds = 0;
        Input keys;
        in >> seconds;
        for (std::string key; in >> key;) keys.down.insert(key);
        todo.push_back({static_cast<int>(seconds * 60), keys});
    } else todo.push_back({60 * 3600, {}});
    Rein again;
    Hang hangs;
    std::vector<double> took, hung;
    std::size_t awake = 0;
    std::vector<Matrix34> body;
    int tick = 0;
    bool done = false;
    for (const auto& [ticks, keys] : todo) for (int i = 0; i < ticks && !done; ++i, ++tick) {
        g.tick(keys, 1 / 60.f);
        if (!g.error().empty()) throw std::runtime_error(g.error());
        auto& horse = g.figures().at("horse");
        json now{{"t", tick}, {"clip", horse.model().model.clips[horse.clip()].name}, {"at", horse.time()}};
        for (const auto& [name, value] : g.facts()) { now["facts"][name] = value; done |= name == "done" && value == "true"; }
        const auto hands = Rein::hands_of(moves.skeleton, g.places());
        for (int s = 0; s < 2; ++s) {
            const auto& side = g.rein("horse").side(s);
            json line;
            for (const auto& p : g.rein("horse").line(s)) line.push_back(of(p));
            now["side"].push_back({{"held", side.held}, {"hold", side.hold}, {"needed", side.needed}, {"short", side.short_by}, {"palm", of(hands.palm[s])}, {"line", line}});
        }
        if (const auto& tack = horse.model().hang) for (const auto& set : tack->sets) if (const auto it = horse.worn.find(set.choice); it != horse.worn.end() && it->second == set.label)
            for (const auto& w : set.swings) if (w.foot >= 0 && w.on >= 0) {   // the tread of each iron as drawn, as in the clip, and the ankle of the rider
                const auto tread = [&](Figure& f) { Vec3 p; Quat q; f.bone(w.node, p, q); return p + unit(q * back(w.rest)) * (w.tip - w.pivot); };
                Figure clip = horse;
                clip.again();
                Vec3 at;
                Quat iron, trunk{0, 0, 0, 1};
                clip.bone(w.node, at, iron);
                if (tack->back >= 0) clip.bone(tack->back, at, trunk), trunk = trunk * back(tack->back_rest);
                const Quat turned = back(trunk) * (iron * back(w.rest));   // 84 degrees with a foot in it, next to none when it hangs empty
                now["iron"][w.foot] = {{"across", 2 * std::acos(std::min(1.f, std::abs(turned.w))) * 57.29578f}, {"drawn", of(tread(horse))}, {"clip", of(tread(clip))}, {"ankle", of(hands.leg[w.foot][2])}};
            }
        if (tick % every == 0) {
            now["pose"] = put(horse.matrices());
            skin(moves.skeleton, g.places(), g.turns(), body);
            now["body"] = put(body);
        }
        j["ticks"].push_back(now);
        const auto from = std::chrono::steady_clock::now();   // the same work once more, with the pose of the horse made anew
        again.step(horse, hands, 1 / 60.f);
        took.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        const auto then = std::chrono::steady_clock::now();
        hangs.step(horse, again, hands, 1 / 60.f);
        hung.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - then).count());
        awake += hangs.awake();
        if (took.back() + hung.back() > 5) std::printf("tick %d: %.1f + %.1f ms\n", tick, took.back(), hung.back());
    }
    std::ranges::sort(took);
    if (!took.empty()) j["ms"] = json::array({took[took.size() / 2], took[took.size() * 99 / 100], took.back()});
    std::ranges::sort(hung);
    if (!hung.empty()) std::printf("what hangs: %.3f ms, the slowest of a hundred %.3f, %.1f pieces awake\n", hung[hung.size() / 2], hung[hung.size() * 99 / 100], double(awake) / hung.size());
    std::ofstream(out + ".json") << j.dump();
    if (!took.empty()) std::printf("%zu pictures, a step %.3f ms, the slowest of a hundred %.3f\n", took.size(), took[took.size() / 2], took[took.size() * 99 / 100]);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 7) return std::puts("rein_probe <Races/Animations> <scripts> <figure.glb> <choice=name,...> <out> <every> [keys]"), 2;
    try { run(argc, argv); } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    return 0;
}
