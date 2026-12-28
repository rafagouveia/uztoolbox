// The rein of a figure that is ridden: a strap of constant length from the ring of the bit to the hand on its side, and the loop between the two hands.
// The clips of the horse and of the rider are mixed while they play, so the strap is worked out in every picture, on the bones rein_l_01 .. 05 and rein_r_01 .. 05,
// and what lies beyond the hands on rein_l and rein_r. A figure without these bones, or that wears nothing with a strap on them, is left alone.
#pragma once
#include "figure.hpp"

#include <array>

namespace catalog {

struct ReinModel {
    static constexpr int kGrounds = 6;
    std::vector<int> under;                                    // the bones that the grounds hang on
    static constexpr int kJoints = 5, kSamples = 4;
    struct Skin { int bones[4] = {-1, -1, -1, -1}; float weights[4] = {}; };
    struct Ground {    // how far a surface stands out over a flat grid, in the rest pose
        static constexpr float kCell = .02f;
        float u0 = 0, v0 = 0;
        int w = 0, h = 0;
        std::vector<float> height;       // under kNone: nothing there
        std::vector<int> skin;           // of each cell, into ReinModel::skins
    };
    struct Body { std::string choice, label; Ground side[2], top; };   // choice empty: the figure itself, else what it may wear
    struct Strap {
        std::string choice, label;
        Vec3 grip[2], middle;                                          // where the hands hold it and where the halves meet, in the rest pose
        Vec3 off[2][kJoints + 1][kSamples];                            // of the strap from the straight line between two joints; the last row: the loop
    };
    int bone[2][kJoints] = {}, end[2] = {}, head = -1, seat = -1;      // nodes
    Vec3 rest[2][kJoints];
    std::vector<Skin> skins;
    std::vector<Body> bodies;
    std::vector<Strap> straps;
};

// From the ring along the joints to the hand, metres: long enough for the gallop, short enough to leave a loop between the hands.
constexpr float kReinLength = 1.22f;

// Finds the straps in the mesh and gives what lies beyond the hands to bones of its own. nullptr: there is no rein.
std::shared_ptr<const ReinModel> rein_of(FigureModel& figure, FigureMesh& mesh);

class Rein {
public:
    struct Hands {
        bool ridden = false;
        Vec3 palm[2];                        // the middle of the closed fingers, in the world
        std::array<Vec3, 3> leg[2];          // hip, knee, ankle
    };
    static Hands hands_of(const Skeleton& s, const Joints& places);   // of who rides; the palm: the middle of what the closed fingers go round
    struct Side { bool held = false; float hold = 0, needed = 0, short_by = 0; };   // needed: from the ring to the hand, straight
    void step(Figure& horse, const Hands& hands, float dt);     // after the horse and the rider were placed
    const Side& side(int s) const { return side_[s]; }
    const std::array<Vec3, 6>& line(int s) const { return shown_[s]; }   // as it was laid, in the world: the ring, the joints, the grip
    void forget() { on_ = false; }
private:
    std::array<Vec3, 6> at_[2], was_[2], shown_[2];   // from the root of the horse
    std::array<Quat, 6> turned_[2];
    std::array<std::array<int, 2 * ReinModel::kGrounds>, (ReinModel::kJoints + 1) * ReinModel::kSamples> last_[2];   // the skin each sample was over
    Vec3 middle_, middle_was_, root_, root_speed_;
    Side side_[2];
    float loose_[2] = {9, 9};                         // seconds since it was let go
    const void* model_ = nullptr;
    const ReinModel::Strap* strap_ = nullptr;
    bool on_ = false;
};

}  // namespace catalog
