// The rein of a ridden figure: held it is in the hand and keeps its length, too short it is let go and not drawn out, let go it hangs as the clip has it.
// rein_tests <figure.glb>; without the file there is nothing to test (77: skipped).
#include "hang.hpp"

#include <algorithm>
#include <cmath>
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
        for (int k = 0; k < 2; ++k) for (int i = 1; i < 6; ++i) {   // back in the clip, but on the horse and on what it wears
            Rein::Last last;
            last.fill(-1);
            Vec3 out;
            CHECK(rein.deep(horse, k, rein.line(k)[i], last, out) < .02f);
        }
        Figure clip = horse;
        clip.again();
        CHECK(length(node_at(clip, "rein_l_04") - shown) < .15f);
        if (const auto& hung = got.model->hang) for (const auto& set : hung->sets) if (set.choice == strap.choice && set.label == strap.label) {
            Hang hang;                                     // what hangs from it: down, and asleep when nothing moves
            hang.step(horse, rein, hands, 1 / 60.f);
            CHECK(hang.awake() == int(set.swings.size()));
            for (int i = 0; i < 360; ++i) hang.step(horse, rein, hands, 1 / 60.f);
            CHECK(hang.awake() == 0);
            int up = 0;
            for (const auto& w : set.swings) {
                Vec3 p;
                Quat q;
                horse.bone(w.node, p, q);
                up += (q * (w.tip - w.pivot)).y > 0;
            }
            CHECK(up == 0);
            const auto ride = [&](float from, float to) {   // a second with the horse going from one pace to another: metres a second
                float widest = 0;
                for (int i = 0; i < 60; ++i) {
                    const float pace = from + (to - from) * std::min(i / 15.f, 1.f);
                    horse.step(1 / 60.f, 1);
                    horse.place(horse.at() + Vec3{0, 0, pace / 60}, {0, 0, 0, 1});
                    rein.step(horse, hands, 1 / 60.f);
                    hang.step(horse, rein, hands, 1 / 60.f);
                    for (const auto& w : set.swings) {
                        Vec3 p;
                        Quat q;
                        horse.bone(w.node, p, q);
                        const float far_off = length(p - horse.at());
                        widest = std::max(widest, std::isfinite(far_off) ? far_off : 1e9f);
                    }
                }
                return widest;
            };
            CHECK(ride(0, 6) < 3);                         // it starts: they wake, and nothing flies off
            CHECK(hang.awake() > 0);
            CHECK(ride(6, 0) < 3);
            for (int i = 0; i < 600; ++i) {                // it stands again: they come to rest
                horse.again();
                rein.step(horse, hands, 0);
                hang.step(horse, rein, hands, 1 / 60.f);
            }
            CHECK(hang.awake() == 0);
        }
    }
    std::puts(failed ? "FAILED" : "ok");
    return failed != 0;
} catch (const std::exception& e) {
    std::puts(e.what());
    return 1;
}
