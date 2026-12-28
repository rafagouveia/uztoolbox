// What hangs on a figure and has no motion of its own in the clips: each piece is a pendulum on a bone, with the weight and the drag of what it is made of.
// It is worked out in every picture after the rein, only for what is worn. A figure without such pieces is left alone.
#pragma once
#include "rein.hpp"

namespace catalog {

struct HangModel {
    struct Swing {
        int node = -1;                 // the bone that is turned; made when the figure is loaded
        std::vector<std::pair<int, float>> at;   // the bones (not nodes) that carry the point it hangs at, and their weights
        Vec3 pivot, tip;               // in the rest pose
        float damp = 2, drag = .05f;   // of its own a second; of the air a metre
        float flutter = 0;             // how much the air shakes it, a part of the drag
        int side = -1;                 // of the horse that it may lie on: 0 left, 1 right, -1 neither
    };
    struct Set { std::string choice, label; std::vector<Swing> swings; };   // of one thing that is worn
    std::vector<Set> sets;
};

// Finds the pieces in the mesh, by their shape and by what they are weighted to, and gives them bones of their own. After rein_of. nullptr: nothing hangs.
std::shared_ptr<const HangModel> hang_of(FigureModel& figure, FigureMesh& mesh);

class Hang {
public:
    void step(Figure& horse, Rein& rein, float dt);     // after Rein::step
    int awake() const { return awake_; }                // how many moved in the last step
    void forget() { model_ = nullptr; }
private:
    struct State { Vec3 pivot, tip, was, slept; float still = 0; Rein::Last last; bool on = false; };
    std::vector<std::vector<State>> states_;            // of each set, of each swing
    const void* model_ = nullptr;
    double time_ = 0;
    int awake_ = 0;
};

}  // namespace catalog
