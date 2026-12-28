// Colours and small pieces every column of the interface is made of.
#pragma once
#include <imgui.h>

#include <string>

namespace catalog {

// Neutral greys, colour only where it means something: those of the editor of UzEngine (editor/src/ui/theme.h). A block is lighter than what is behind it; kBack: the studio of the renderer, wherever no model is seen.
inline constexpr ImU32 kBehind = IM_COL32(18, 19, 20, 255), kBack = IM_COL32(0x25, 0x26, 0x28, 255), kPanel = IM_COL32(25, 26, 27, 255), kStrip = IM_COL32(32, 33, 34, 255), kEdge = IM_COL32(40, 41, 42, 255), kLine = IM_COL32(50, 51, 52, 255),
                kRaised = IM_COL32(37, 38, 39, 255), kHover = IM_COL32(43, 44, 46, 255), kSelected = IM_COL32(52, 53, 55, 255), kEmpty = IM_COL32(74, 74, 74, 255), kPulled = IM_COL32(110, 110, 110, 255),
                kText = IM_COL32(229, 229, 229, 255), kDim = IM_COL32(160, 160, 160, 255), kFaint = IM_COL32(128, 128, 128, 255), kAccent = IM_COL32(238, 238, 238, 255),
                kBlue = IM_COL32(137, 185, 239, 255), kWarn = IM_COL32(228, 187, 117, 255), kDone = IM_COL32(28, 46, 31, 255), kDoneText = IM_COL32(134, 200, 142, 255);

inline ImFont* bold() {
    const auto& fonts = ImGui::GetIO().Fonts->Fonts;
    return fonts.Size > 1 ? fonts[1] : nullptr;
}

// A row of joined buttons; returns the one pressed, or -1.
inline int segments(const char* id, const char* const* names, int count, int chosen) {
    int pressed = -1;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {1, 0});
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine();
        const bool on = i == chosen;
        ImGui::PushStyleColor(ImGuiCol_Button, on ? kSelected : kPanel);
        ImGui::PushStyleColor(ImGuiCol_Text, on ? kAccent : kDim);
        if (ImGui::Button(names[i])) pressed = i;
        ImGui::PopStyleColor(2);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return pressed;
}

inline void column(const char* name, ImVec2 at, ImVec2 size, ImGuiWindowFlags more = 0) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | more);
}

void work_sign(ImDrawList* draw, ImVec2 middle, float radius, bool waiting);                // something is being made (app_ui.cpp)
void share_bar(ImDrawList* draw, ImVec2 lo, float width, float height, float share);         // of the usual time of a job; nothing where nobody knows it

std::string clock_of(double time, const char* as = "%H:%M");                                                          // 18:09 (app_activity.cpp)

inline std::string clipped(const std::string& text, float width) {   // with an ellipsis when it does not fit
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::string s = text;
    while (!s.empty() && ImGui::CalcTextSize((s + "\xe2\x80\xa6").c_str()).x > width) {
        do s.pop_back(); while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80);
        if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xc0) s.pop_back();
    }
    return s + "\xe2\x80\xa6";
}

// The grey bar over a part of a column, with a few words at its right end. open: -1 it cannot be closed; else 0 closed, 1 open, with a chevron, and true when it was pressed.
inline bool heading_bar(const std::string& text, const std::string& tail = {}, int open = -1) {
    const float scale = ImGui::GetStyle().FontScaleDpi, line = ImGui::GetTextLineHeight();
    ImGui::Dummy({1, 1 * scale});
    const auto lo = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::max(1.f, ImGui::GetContentRegionAvail().x), line + 5 * scale};
    bool pressed = false;
    if (open < 0) ImGui::Dummy(size);
    else {
        ImGui::PushID(text.c_str());
        pressed = ImGui::InvisibleButton("heading", size);
        ImGui::PopID();
    }
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(lo, {lo.x + size.x, lo.y + size.y}, open >= 0 && ImGui::IsItemHovered() ? kHover : kStrip, 4 * scale);
    float x = lo.x + 8 * scale;
    const float y = lo.y + (size.y - line) / 2;
    if (open >= 0) {
        const ImVec2 m{x + 4 * scale, lo.y + size.y / 2};
        const float r = 3.6f * scale;
        if (open) { draw->PathLineTo({m.x - r, m.y - r / 2}); draw->PathLineTo({m.x, m.y + r / 2}); draw->PathLineTo({m.x + r, m.y - r / 2}); }
        else { draw->PathLineTo({m.x - r / 2, m.y - r}); draw->PathLineTo({m.x + r / 2, m.y}); draw->PathLineTo({m.x - r / 2, m.y + r}); }
        draw->PathStroke(kText, 1.4f * scale);
        x += 18 * scale;
    }
    const float tail_wide = tail.empty() ? 0 : ImGui::CalcTextSize(tail.c_str()).x;
    if (!tail.empty()) draw->AddText({lo.x + size.x - 8 * scale - tail_wide, y}, kDim, tail.c_str());
    ImGui::PushFont(bold(), 0);
    draw->AddText({x, y}, kText, clipped(text, lo.x + size.x - 8 * scale - (tail_wide > 0 ? tail_wide + 8 * scale : 0) - x).c_str());
    ImGui::PopFont();
    return pressed;
}

}  // namespace catalog
