// What is being made at this moment (owner 2026-12-24: without a sign of it he is lost): the notes of Pipeline/panel/now.py, one small file for each job in cache/now.
#pragma once
#include "library.hpp"
#include <optional>

namespace catalog {

struct Job {
    std::string item, step, what;        // the folder of its creature or map (empty: of another project); the key of the step; in a few words
    std::vector<std::string> pieces;
    double about = 0, since = 0;         // its usual seconds, 0: nobody knows; when it began
    bool waiting = false;                // it stands in a queue
    std::string model;                   // a preview this window is building: of which model of the item
    bool operator==(const Job&) const = default;
};
std::vector<Job> read_jobs(const std::filesystem::path& folder, double now);   // those that still count: the program runs, the time is not over; what waits comes last, else the oldest first
void settle_queue(std::vector<Job>& jobs);         // in that order; a piece that is worked on, or that waits by itself, is not in the great queue as well
std::vector<Job> paints_of(const Library& library, double now);                // the paints uz_paint.py tells about in the list
float share_of(const Job& job, double now);        // elapsed of the usual time, at most .95 until it has ended; 0: nobody knows
std::string elapsed(double seconds);               // 1:12, 2:05:10
std::string step_title(const std::string& key);    // high: High
int step_of(const Listed& model, const std::string& key);                      // its place among the steps; -1: none
bool makes(const Job& job, const std::string& piece);                          // BeamA is the Beam A
std::string pieces_of(const Job& job);             // BeamA, BeamB +3
std::string line_of(const Job& job, double now);   // High: BeamA, 1:12
std::string count_of(const std::vector<Job>& jobs);   // 3 at work, 47 in the queue

// What a session shows the owner in their open window (owner 2026-12-26: "quando for me mostra uma coisa move la a camera"): the one file of Pipeline/panel/show.py, cache/show.json.
struct Pointed {
    long long id = 0;
    std::string model, mode, clip, words, note;   // words and note are written over the picture
    std::vector<float> eye;              // yaw, pitch, zoom[, x, y, z], as --eye; empty: the camera stays
    float time = -1;                     // the clip stands still at this moment; less than 0: it plays
    std::vector<std::string> hide;       // pieces of the model (pieces.hpp); empty, as `only`: what the owner has chosen stays
    std::string only;
};
std::optional<Pointed> read_pointed(const std::filesystem::path& file, double now);   // none: nothing is shown, or its time is over

// What became ready and waits for the owner's word, "Para ver" (owner 2026-12-27): one file for each piece, Pipeline/panel/to_see.py lays them in cache/to_see and reads the answers.
struct ToSee {
    std::string key, title, model, tab, picture, look;   // key: the name of its file, one for each piece; look: what to look at, in one line
    long long version = 0;               // a newer one of the same piece has its own answer
    double ready = 0;
    bool operator==(const ToSee&) const = default;
};
std::vector<ToSee> read_to_see(const std::filesystem::path& folder);           // those without an answer, the newest first
void answer(const std::filesystem::path& folder, const ToSee& item, bool accepted, const std::string& why, double now);   // a file in folder/answers, nothing else; throws when it cannot be written

struct Change { std::string item, piece, text; double time = 0; };              // "high ready"; piece empty: of the whole creature or map
std::vector<Change> changes_between(const Library& before, const Library& after, double now);

}  // namespace catalog
