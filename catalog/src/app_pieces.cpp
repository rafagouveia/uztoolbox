// The pieces of the open model, over its picture: an eye for each, a click hides it or shows it again.
#include "app.hpp"
#include "icons.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cmath>

using ImGui::GetWindowDrawList;

namespace catalog {

const PieceChoice& App::piece_choice() const {
    static const PieceChoice all;
    const auto at = choices_.find(open_id());
    return at == choices_.end() ? all : at->second;
}

bool App::shows_piece(const Piece& piece) const { return piece_choice().shows(piece, pieces_); }

void App::list_pieces() {
    pieces_.clear();
    if (renderer_.model() && !in_scene()) pieces_ = pieces_of(*renderer_.model(), entry_id_.empty() ? PieceTable{} : read_pieces(root_ / wide(entry_id_) / "Docs" / "pieces.json"));
    view_.hidden = {};
    for (const auto& p : pieces_) if (!shows_piece(p)) for (const auto d : p.draws) view_.hidden.set(d);
}

void App::choose_pieces(PieceChoice choice) {
    if (choice == PieceChoice{}) choices_.erase(open_id());
    else choices_[open_id()] = std::move(choice);
    list_pieces();
    wake();
}

std::string App::hide_pieces(const std::vector<std::string>& names, const std::string& only) {
    list_pieces();
    PieceChoice choice;
    std::string wrong;
    const auto named = [&](const std::string& name) {
        const auto at = std::find_if(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return same_piece(p.name, name); });
        if (at != pieces_.end()) return at->name;
        std::string all;
        for (const auto& p : pieces_) all += (all.empty() ? "" : ", ") + p.name;
        if (wrong.empty()) wrong = "There is no piece " + name + " here. There is: " + (all.empty() ? "nothing to hide" : all) + ".";
        return std::string();
    };
    if (!only.empty()) choice.only = named(only);
    for (const auto& n : names)
        if (const auto name = named(n); !name.empty()) {
            if (std::any_of(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return p.always && p.name == name; })) { if (wrong.empty()) wrong = name + " always stays: it is the base garment."; }
            else choice.hidden.insert(name);
        }
    choose_pieces(std::move(choice));
    return wrong;
}

void App::press_piece(const std::string& name, bool twice, bool alone) {   // twice: the second click of two, the first of which has already hidden or shown it
    auto choice = twice ? before_click_ : piece_choice();
    before_click_ = choice;
    if (twice || alone) {
        const bool was = same_piece(choice.only, name);
        choice = {};
        if (!was) choice.only = name;
        return choose_pieces(std::move(choice));
    }
    if (!choice.only.empty()) {   // what is seen now is what the next click starts from
        choice.hidden.clear();
        for (const auto& p : pieces_) if (!shows_piece(p)) choice.hidden.insert(p.name);
        choice.only.clear();
    }
    if (!std::erase_if(choice.hidden, [&](const std::string& h) { return same_piece(h, name); })) choice.hidden.insert(name);
    choose_pieces(std::move(choice));
}

void App::pieces_switch() {
    if (icon_switch({Icon::Pieces, "pieces", "What the model is made of, each to hide or to show."}, pieces_open_)) pieces_open_ = !pieces_open_;
}

void App::count_pieces(std::string& triangles, std::string& vertices) const {
    if (view_.hidden.none()) return;
    std::size_t seen = 0, gone = 0;
    for (const auto& p : pieces_) shows_piece(p) ? seen += p.triangles : ++gone;
    triangles = thousands(static_cast<std::int64_t>(seen)) + " of " + thousands(static_cast<std::int64_t>(renderer_.model()->triangles())) + " triangles";
    vertices = std::to_string(gone) + " of " + std::to_string(pieces_.size()) + " pieces hidden";
}

void App::piece_list(ImVec2 at, ImVec2 size) {
    if (!has_pieces() || !pieces_open_ || in_render() || in_effect() || !renderer_.model()) return;
    const float edge = px(10), beside = px(kGrip + 6), pad = px(8), eye = px(20), row = ImGui::GetTextLineHeight() + px(9), head = row;
    float name = ImGui::CalcTextSize("pieces").x, count = 0;
    for (const auto& p : pieces_) {
        name = std::max(name, ImGui::CalcTextSize(p.name.c_str()).x);
        count = std::max(count, ImGui::CalcTextSize(shortened(static_cast<std::int64_t>(p.triangles)).c_str()).x);
    }
    const float width = std::min(pad * 2 + eye + px(8) + name + px(16) + count, size.x * .5f), high = std::min(head + row * pieces_.size() + pad, size.y - edge * 2 - px(90));
    if (width < px(90) || high < head + row) return;
    const ImVec2 back = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({at.x + beside, at.y + edge});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 200));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, px(4));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::BeginChild("pieces", {width, high}, ImGuiChildFlags_AlwaysUseWindowPadding);
    auto* draw = GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const auto mark = [&](Icon icon, ImVec2 lo, ImU32 ink) { draw_icon(draw, icon, {std::floor(lo.x + pad), std::floor(lo.y + (row - eye) / 2)}, scale_, ink); };
    {
        const auto lo = ImGui::GetCursorScreenPos();
        const bool all = view_.hidden.none();
        if (ImGui::InvisibleButton("show all", {width, head}) && !all) choose_pieces({});
        const bool over = !all && ImGui::IsItemHovered();
        if (over) draw->AddRectFilled(lo, {lo.x + width, lo.y + head}, kRaised);
        if (!all) {
            mark(Icon::Shown, lo, kAccent);
            ImGui::SetItemTooltip("Shows all pieces again.");
        }
        draw->AddText({lo.x + pad + eye + px(8), lo.y + (row - line) / 2}, all ? kDim : kAccent, all ? "pieces" : "show all");
        draw->AddLine({lo.x, lo.y + head - 1}, {lo.x + width, lo.y + head - 1}, kLine);
        all_at_ = {lo.x + width / 2, lo.y + head / 2};
    }
    std::string pressed;
    bool twice = false;
    piece_at_.assign(pieces_.size(), {});
    for (std::size_t i = 0; i < pieces_.size(); ++i) {
        const auto& p = pieces_[i];
        const auto lo = ImGui::GetCursorScreenPos();
        const bool seen = shows_piece(p);
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("piece", {width, row});
        ImGui::PopID();
        piece_at_[i] = {lo.x + width / 2, lo.y + row / 2};
        if (p.always) ImGui::SetItemTooltip("The base garment always stays.");
        else {
            if (ImGui::IsItemClicked()) {
                pressed = p.name;
                twice = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && same_piece(clicked_, p.name);
            }
            if (ImGui::IsItemHovered()) draw->AddRectFilled(lo, {lo.x + width, lo.y + row}, kRaised);
            ImGui::SetItemTooltip("A click hides it or shows it.\nA double click, or Alt and a click: it alone, and again: all of them.");
            mark(seen ? Icon::Shown : Icon::Hidden, lo, seen ? kText : kDim);
        }
        const auto many = shortened(static_cast<std::int64_t>(p.triangles));
        const float tail = ImGui::CalcTextSize(many.c_str()).x;
        draw->AddText({lo.x + pad + eye + px(8), lo.y + (row - line) / 2}, seen ? kText : kDim, clipped(p.name, width - pad * 2 - eye - px(16) - tail).c_str());
        draw->AddText({lo.x + width - pad - tail, lo.y + (row - line) / 2}, kDim, many.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(back);
    if (!pressed.empty()) {
        press_piece(pressed, twice, ImGui::GetIO().KeyAlt);
        clicked_ = twice ? std::string() : pressed;   // a third click is a first one again
    }
}

}  // namespace catalog
