// The window of a package: a model with all its originals leaves in one file, or comes in from one. The work itself: package_desk.cpp.
#include "app.hpp"
#include "ui_parts.hpp"

#include <shellapi.h>

#include <cstdio>

namespace catalog {
namespace {
using At = PackageDesk::Step;

std::string size_of(std::uint64_t bytes) {
    char text[32];
    if (bytes >= 1'000'000'000) std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / 1e9);
    else std::snprintf(text, sizeof text, "%.*f MB", bytes >= 10'000'000 ? 0 : 1, static_cast<double>(bytes) / 1e6);
    return text;
}

std::string count_of(std::uint64_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

std::string names_of(const std::vector<std::string>& names) {
    std::string all;
    for (const auto& n : names) all += (all.empty() ? "" : ", ") + n;
    return all;
}

std::string full_path(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}

std::string doing(const PackageDesk& desk) {   // the part that is at work, in words
    const auto what = desk.told().what;
    if (desk.step() == At::Looking) return "Choosing and checking the files";
    if (what == "reading") return "Reading the files";
    if (what == "taking apart") return "Looking for what the files have in common";
    if (what == "measuring") return "Looking for the smallest way to pack them";
    if (what == "packing") return "Packing";
    if (what == "comparing") return "Comparing with what is here";
    if (what == "importing") return "Unpacking and checking";
    return desk.exports() ? "Starting to pack" : "Reading the package";
}

float share_of(const PackageDesk& desk) {
    const auto told = desk.told();
    return told.total ? std::clamp(static_cast<float>(static_cast<double>(told.done) / static_cast<double>(told.total)), 0.f, 1.f) : 0;
}

void file_list(const std::vector<std::string>& files, std::uint64_t all, std::size_t most) {
    for (std::size_t i = 0; i < std::min(most, files.size()); ++i) {
        const auto& f = files[i];
        ImGui::TextDisabled("%s", clipped(f, ImGui::GetContentRegionAvail().x).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.c_str());
    }
    if (const auto shown = std::min(most, files.size()); all > shown) ImGui::TextDisabled("and %llu more", static_cast<unsigned long long>(all - shown));
}
}  // namespace

void App::export_package() {
    package_shown_ = true;
    if (!packages_->busy()) packages_->begin_export(entry_id_, entry_id_.substr(entry_id_.rfind('/') + 1));
    wake();
}

void App::import_package() {
    if (packages_->busy()) package_shown_ = true;
    else if (window_) packages_->ask_package(window_);
    wake();
}

void App::tend_package() {
    if (packages_->poll()) wake();
    const auto now = packages_->step(), before = std::exchange(package_was_, now);
    if (now == before) return;
    if (now == At::Importing || before == At::Closed) package_shown_ = true;   // the package was chosen
    if (now == At::Imported) {
        read_index(true);   // its entry came with it
        if (helpers_) refresh_at_ = 1;
    }
}

Cell App::package_cell() {   // in the status bar, while its window is put away
    const auto& desk = *packages_;
    Cell c{.name = "package", .rank = 2, .least = px(180), .ink = kText};
    const auto name = desk.name().empty() ? std::string("package") : desk.name();
    switch (desk.step()) {
        case At::Packed: c.text = name + " is packed"; c.ink = kDoneText; break;
        case At::Imported: c.text = name + " was imported"; c.ink = kDoneText; break;
        case At::Failed: case At::Stopped: c.text = name + (desk.exports() ? " was not exported" : " was not imported"); c.ink = kWarn; break;
        case At::Differs: c.text = name + ": files here differ from the package"; c.ink = kWarn; break;
        case At::Ready: c.text = name + " can be exported"; break;
        default:
            c.text = name + "  \xc2\xb7  " + doing(desk);
            if (const float share = share_of(desk); share > 0) c.text += "  " + std::to_string(static_cast<int>(share * 100)) + " %";
            c.sign = 1;
    }
    c.buttons = {{"show", [this] { package_shown_ = true; wake(); }}};
    return c;
}

void App::package_window() {
    auto& desk = *packages_;
    const auto step = desk.step();
    const auto screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(screen);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(18, 19, 20, 205));
    ImGui::Begin("package", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    if (ImGui::IsWindowAppearing()) ImGui::SetWindowFocus();
    const float wide = std::min(px(600), screen.x - px(24));
    ImGui::SetCursorPos({std::round((screen.x - wide) / 2), std::round(std::max(px(12), screen.y * .22f))});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanel);
    ImGui::PushStyleColor(ImGuiCol_Border, kLine);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {px(18), px(16)});
    ImGui::SetNextWindowSizeConstraints({wide, 0}, {wide, screen.y * .74f});
    ImGui::BeginChild("block", {wide, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);

    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.25f);
    ImGui::TextUnformatted(desk.name().empty() ? desk.exports() ? "Export package" : "Import package" : desk.name().c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("%s", desk.exports() ? "Export package: the model with all its originals in one file" : "Import package");
    ImGui::Dummy({1, px(6)});
    ImGui::PushTextWrapPos(0);
    const auto say = [](const std::string& text) { ImGui::TextUnformatted(text.c_str()); };
    const auto warn = [&](const std::string& text) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); say(text); ImGui::PopStyleColor(); };
    const auto good = [&](const std::string& text) { ImGui::PushStyleColor(ImGuiCol_Text, kDoneText); say(text); ImGui::PopStyleColor(); };
    const auto& found = desk.found();
    switch (step) {
        case At::Ready:
            say(count_of(found.files, "file", "files") + ", " + size_of(found.bytes) + ". The package is smaller, and everything comes out of it exactly as it is here.");
            if (found.others) say(count_of(found.others, "file names", "files name") + " other creatures (" + names_of(found.names) + ") and will go with it, because the model or the catalogue needs " + (found.others == 1 ? "it." : "them."));
            if (found.left) ImGui::TextDisabled("%s", (count_of(found.left, "note", "notes") + " about other creatures " + (found.left == 1 ? "stays" : "stay") + " out.").c_str());
            break;
        case At::Stopped:
            warn("This model cannot be exported yet. No package was written.");
            for (const auto& s : found.stops) {
                ImGui::Dummy({1, px(2)});
                say(s.what + " (" + count_of(s.count, "place", "places") + ")");
                file_list(s.files, s.files.size(), 6);
            }
            break;
        case At::Packed: {
            const auto& p = desk.packed();
            good("Packed: " + size_of(p.size) + " for " + count_of(p.files, "file", "files") + " of " + size_of(p.bytes) + ".");
            ImGui::TextDisabled("%s", full_path(desk.file()).c_str());
            break;
        }
        case At::Differs: {
            const auto& i = desk.imported();
            warn(count_of(i.differing.size(), "file here is", "files here are") + " not the same as in the package. Nothing was changed yet.");
            file_list(i.differing, i.differing.size(), 8);
            ImGui::Dummy({1, px(2)});
            ImGui::TextDisabled("keep mine: only the files that are missing here come in.");
            ImGui::TextDisabled("%s", ("replace: those of the package come in, and yours are moved to " + desk.id() + "/Temp/before-import.").c_str());
            break;
        }
        case At::Imported: {
            const auto& i = desk.imported();
            good(i.written ? count_of(i.written, "file", "files") + " came in." : std::string("Everything was here already."));
            if (i.written && i.same) ImGui::TextDisabled("%s", (count_of(i.same, "file was", "files were") + " here already.").c_str());
            if (!i.differing.empty() && !i.listed) ImGui::TextDisabled("%s", (count_of(i.differing.size(), "file of yours was", "files of yours were") + " kept.").c_str());
            else if (!i.differing.empty()) ImGui::TextDisabled("%s", ("Your " + count_of(i.differing.size(), "file is", "files are") + " in " + desk.id() + "/Temp/before-import.").c_str());
            break;
        }
        case At::Failed: warn(desk.why()); break;
        case At::Looking: case At::Packing: case At::Importing: {
            const float share = share_of(desk);
            const int seconds = static_cast<int>(desk.seconds());
            say(doing(desk) + (share > 0 ? "  \xc2\xb7  " + std::to_string(static_cast<int>(share * 100)) + " %" : std::string("\xe2\x80\xa6")));
            const auto at = ImGui::GetCursorScreenPos();
            const float bar = ImGui::GetContentRegionAvail().x;
            ImGui::GetWindowDrawList()->AddRectFilled(at, {at.x + bar, at.y + px(6)}, kEmpty, px(3));
            share_bar(ImGui::GetWindowDrawList(), at, bar, px(6), share);
            ImGui::Dummy({1, px(8)});
            char clock[96];
            std::snprintf(clock, sizeof clock, "%d:%02d%s", seconds / 60, seconds % 60, step == At::Packing ? "  \xc2\xb7  a large model takes many minutes; the catalogue can be used meanwhile" : "");
            ImGui::TextDisabled("%s", clock);
            break;
        }
        case At::Closed: break;
    }
    ImGui::PopTextWrapPos();

    ImGui::Dummy({1, px(8)});
    bool put_away = ImGui::IsKeyPressed(ImGuiKey_Escape) || step == At::Closed;
    ImGui::BeginDisabled(desk.asking());
    if (step == At::Ready) {
        if (ImGui::Button("choose the place") && window_) desk.ask_place(window_);
        ImGui::SameLine();
    } else if (step == At::Packed) {
        if (ImGui::Button("open the folder")) ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + desk.file().wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        ImGui::SameLine();
    } else if (step == At::Differs) {
        if (ImGui::Button("keep mine")) desk.import_with(package::Differing::Keep);
        ImGui::SameLine();
        if (ImGui::Button("replace")) desk.import_with(package::Differing::Replace);
        ImGui::SameLine();
    } else if (step == At::Imported) {
        const auto& all = library_->entries;
        ImGui::BeginDisabled(std::none_of(all.begin(), all.end(), [&](const Entry& e) { return e.id == desk.id(); }));   // until the list was read again
        if (ImGui::Button("show the model")) open(desk.id()), put_away = true;
        ImGui::EndDisabled();
        ImGui::SameLine();
    } else if (desk.busy()) {
        if (ImGui::Button("cancel")) desk.cancel();
        ImGui::SameLine();
    }
    if (ImGui::Button(desk.busy() ? "go on beside" : "close")) put_away = true;
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::End();
    if (put_away && !desk.asking()) {
        package_shown_ = false;
        desk.close();   // what is at work goes on, and the status bar tells of it
        wake();
    }
}

}  // namespace catalog
