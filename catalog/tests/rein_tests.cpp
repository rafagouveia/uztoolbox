// The rein of a ridden figure: held it is in the hand and keeps its length, too short it is let go and not drawn out, let go it hangs as the clip has it.
// rein_tests <figure.glb>; without the file there is nothing to test (77: skipped).
#include "rein.hpp"

#include <algorithm>
#include <cstdio>

using namespace catalog;

namespace {
int failed = 0;
#define CHECK(x) do { if (!(x)) { ++failed; std::printf("line %d: %s\n", __LINE__, #x); } } while (0)

float long_of(const std::array<Vec3, 6>& line) {
    float out = 0;
    for (int i = 0; i < 5; ++i) out += length(line[i + 1] - line[i]);
    return out;
}
Vec3 node_at(Figure& f, const char* name) {
    Vec3 p;
    Quat q;
    f.bone(f.model().node(name), p, q);
    return p;
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc < 2 || !std::filesystem::exists(argv[1])) return std::puts("no figure: skipped"), 77;
    const auto got = load_figure(argv[1]);
    CHECK(got.model->rein);
    if (!got.model->rein) return 1;
    for (const auto& strap : got.model->rein->straps) {
        std::printf("%s %s\n", strap.choice.c_str(), strap.label.c_str());
        Figure horse(got.model);
        horse.worn[strap.choice] = strap.label;
        horse.place({3, 0, -2}, {0, 0, 0, 1});
        Rein rein;
        Rein::Hands hands;
        const auto run = [&](float seconds, float swing, bool measure) {
            for (int i = 0; i < seconds * 60; ++i) {
                horse.step(1 / 60.f, 1);
                const Vec3 seat = node_at(horse, "saddle");
                const float s = swing * std::sin(i * .12f);
                for (int k = 0; k < 2; ++k) {
                    const float out = k ? -1.f : 1.f;
                    hands.palm[k] = seat + Vec3{.12f * out, .33f + s, .55f + s};
                    hands.leg[k] = {seat + Vec3{.15f * out, .1f, 0}, seat + Vec3{.42f * out, -.2f, .3f}, seat + Vec3{.42f * out, -.65f, .1f}};
                }
                rein.step(horse, hands, 1 / 60.f);
                if (!measure) continue;
                for (int k = 0; k < 2; ++k) {
                    CHECK(rein.side(k).held);
                    CHECK(length(rein.line(k)[5] - hands.palm[k]) < .005f);
                    CHECK(std::abs(long_of(rein.line(k)) / kReinLength - 1) < .01f);
                }
                if (failed > 8) return;
            }
        };
        run(.5f, 0, false);
        CHECK(!rein.side(0).held && !rein.side(1).held);   // nobody rides
        hands.ridden = true;
        run(1.5f, 0, false);
        run(4, .04f, true);                                // in the hands, which move
        const Vec3 far_off{0, 1.5f, -3};
        for (int i = 0; i < 60; ++i) {
            horse.step(1 / 60.f, 1);
            for (auto& p : hands.palm) p = horse.at() + far_off;
            rein.step(horse, hands, 1 / 60.f);
        }
        for (int k = 0; k < 2; ++k) {
            CHECK(!rein.side(k).held && rein.side(k).needed > kReinLength);
            CHECK(long_of(rein.line(k)) < kReinLength * 1.05f);   // let go, not drawn out
        }
        hands.ridden = false;
        run(2, 0, false);
        const Vec3 shown = node_at(horse, "rein_l_04");
        horse.again();
        CHECK(length(node_at(horse, "rein_l_04") - shown) < .002f);   // back in the clip
    }
    std::puts(failed ? "FAILED" : "ok");
    return failed != 0;
} catch (const std::exception& e) {
    std::puts(e.what());
    return 1;
}
