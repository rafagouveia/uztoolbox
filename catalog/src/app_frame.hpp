// How the window is divided (owner 2026-12-26: "um layout novo da engine mais parecido com o do vscode, vai ficar bem top no catalogo"): the rounded blocks of the
// editor of UzEngine, which follow VS Code. A bar of activities and its side bar are one block, then the model, what is below it and its details. Measures and
// colours are those of editor/src/ui (theme.h, blocks.cpp, workspace.cpp, shell.cpp).
#pragma once
#include <imgui.h>

#include <functional>
#include <string>
#include <vector>

namespace catalog {

struct Pane {
    ImVec2 at{}, size{};
    bool there() const { return size.x > 0 && size.y > 0; }
    ImVec2 end() const { return {at.x + size.x, at.y + size.y}; }
};

struct Sides {   // what is open, and how wide it was pulled, at 100%
    bool list = true, below = true, panel = true;
    float list_wide = 300, panel_wide = 340, below_high = 0;   // below_high: what the row of the clips is taller, for all their names
    bool operator==(const Sides&) const = default;
};
inline constexpr float kListWide = 300, kPanelWide = 340, kNarrowest = 240, kWidest = 640, kHighest = 420;

struct Frame { Pane activity, list, model, below, panel, status, list_grip, panel_grip; };   // in whole pixels; what is closed has no size. The grips are the arrows of the two sides: a small button over the edge of the model, or the whole strip that a closed side leaves
Frame frame_of(ImVec2 screen, float scale, const Sides& sides, float bar, int below, bool has_panel);   // bar: the height of a row of controls. below: 0 nothing, 1 a row, 2 a row that can be pulled taller

// The line at the foot takes every message of the window (owner 2026-12-26: "mover as mensagens que aparecem no top do layout para uma barra no footer"). Each has a cell; where there is not
// room for all, the lowest rank is served first, a text is cut with an ellipsis down to `least`, and a cell that has not even that much is left out. The whole text is in its tip.
struct Cell {
    std::string name, text, tip;             // name: for whoever looks for it; tip: under the whole text, when the mouse is on it
    int rank = 0;
    bool right = false;                      // it stands at the right end
    float least = 0;                         // 0: it is not cut
    ImU32 ink = 0;
    int sign = 0;                            // before the text: 1 at work, 2 waiting, 3 a film is being taken
    float share = 0;                         // of its usual time, a line under it
    std::function<void()> press;
    std::vector<std::pair<std::string, std::function<void()>>> buttons;   // behind the text
    float whole = 0, wide = 0;               // what it would need, what it got
    ImVec2 at{};
    std::string drawn;                       // the text as it is seen
};
void share_foot(std::vector<Cell>& cells, float room, float apart);

inline constexpr float kGap = 5, kCorner = 8, kActivityWide = 46, kStatusHigh = 26, kGrip = 16, kGripHigh = 52;   // at 100%

}  // namespace catalog
