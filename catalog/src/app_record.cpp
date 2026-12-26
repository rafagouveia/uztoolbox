// A short film of the model in the cinematic light, as it is seen: one click begins it, one ends it, and the file lies on the clipboard, to be pasted into a chat. While it is taken the view has the shape of the
// film and shows the very picture that goes into it: nothing is drawn twice.
#include "app.hpp"
#include "icons.hpp"
#include "recorder.hpp"
#include "ui_parts.hpp"

#include <shellapi.h>

#include <cmath>
#include <ctime>
#include <fstream>

namespace catalog {
namespace {

constexpr ImU32 kRecording = IM_COL32(0xe0, 0x3c, 0x31, 255);
constexpr ULONGLONG kNoteFor = 12'000;   // ms that a kept film is told of

double seconds_of(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double>(t.time_since_epoch()).count(); }

}  // namespace

std::string film_name(const std::string& model, const std::string& clip, int hour, int minute) {
    std::string out;
    const auto add = [&](const std::string& text) {   // what every system and every chat takes in a name
        if (text.empty()) return;
        if (!out.empty()) out += '-';
        for (const char c : text) {
            const bool plain = std::isalnum(static_cast<unsigned char>(c)) || c == '_';
            if (plain) out += c;
            else if (!out.empty() && out.back() != '-') out += '-';
        }
        while (!out.empty() && out.back() == '-') out.pop_back();
    };
    add(model);
    add(clip);
    char at[8];
    std::snprintf(at, sizeof at, "%02d%02d", hour, minute);
    add(at);
    return out;
}

bool App::can_record() const { return mode() == Mode::Cinematic && renderer_.model() && !renderer_.away() && !in_process() && !in_screenshots() && !in_render() && !in_effect() && !in_moves() && in_area(); }

bool App::filming() const { return film_ && !film_ending_; }
double App::film_seconds() const { return filming() ? film_->seconds() : 0; }

void App::start_film(const std::filesystem::path& file, double most) {
    if (film_ || !can_record()) return;
    film_ = std::make_unique<Recorder>(*renderer_.device(), file);
    film_most_ = most;
    film_since_ = seconds_of(std::chrono::steady_clock::now());
    film_note_.clear();
    wake();
}

void App::film_now() {   // the button and its key
    if (film_) return end_film();
    const auto folder = root_ / "Videos";
    std::error_code none;
    std::filesystem::create_directories(folder, none);
    if (!std::filesystem::exists(folder / ".gitignore", none)) std::ofstream(folder / ".gitignore", std::ios::binary) << "*\n";
    const auto* entry = find(*library_, open_id()).entry;
    const auto now = std::time(nullptr);
    std::tm at{};
    localtime_s(&at, &now);
    const auto name = film_name(view_.only >= 0 ? object_name(view_.only) : entry ? entry->name : "Model", view_.clip >= 0 ? renderer_.model()->clips[view_.clip].name : "", at.tm_hour, at.tm_min);
    auto file = folder / wide(name + ".mp4");
    for (int i = 2; std::filesystem::exists(file, none); ++i) file = folder / wide(name + '-' + std::to_string(i) + ".mp4");
    try {
        film_kept_.clear();
        film_own_ = true;
        start_film(file);
    } catch (const std::exception& e) { tell_film(std::string("the film was not begun: ") + e.what()); }
}

void App::end_film() {
    if (!filming()) return;
    film_->stop(film_->last() + .5 / Recorder::kRate);
    film_ending_ = true;
    wake();
}

void App::tell_film(const std::string& what) {
    film_note_ = what;
    film_note_until_ = GetTickCount64() + kNoteFor;
}

// Each picture of the interface, before anything is drawn.
void App::tend_film() {
    if (can_record() && !window_open_ && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F9, false)) film_now();
    if (!film_note_.empty()) {
        if (GetTickCount64() > film_note_until_) film_note_.clear();
        wake();
    }
    if (!film_) return;
    wake();   // it goes on while nothing moves
    if (filming()) {
        const double since = seconds_of(frame_at_) - std::max(film_->last(), film_since_);   // nothing was drawn for so long: the window was away
        if (!can_record() || film_->broken() || film_->seconds() >= film_most_ || since > (film_->begun() ? 1 : 10)) end_film();
    }
    if (!film_ending_) return;
    try {
        film_->poll();
        if (!film_->ended()) return;
        film_told_ = {film_->file(), film_->seconds(), film_->written(), film_->repeated(), film_->by_card(), film_->error()};
    } catch (const std::exception& e) { film_told_ = {film_->file(), film_->seconds(), 0, 0, false, e.what()}; }
    film_.reset();
    film_ending_ = false;
    if (!film_told_.error.empty()) tell_film("the film was not kept: " + film_told_.error);
    else if (std::exchange(film_own_, false)) {
        film_kept_ = film_told_.file;
        const bool copied = window_ && copy_file_to_clipboard(window_, film_kept_);
        tell_film(copied ? "v\xc3\xad" "deo copiado, cole no WhatsApp" : "v\xc3\xad" "deo guardado em Videos");
    }
}

void App::film_part(ImVec2& at, ImVec2& size) const {   // of the view: what the film shows, in its shape
    if (!filming()) return;
    constexpr float shape = static_cast<float>(Recorder::kWidth) / Recorder::kHeight;
    const ImVec2 now{std::floor(std::min(size.x, size.y * shape)), std::floor(std::min(size.y, size.x / shape))};
    at = {std::floor(at.x + (size.x - now.x) / 2), std::floor(at.y + (size.y - now.y) / 2)};
    size = now;
    ImGui::SetCursorScreenPos(at);
}

ImVec2 App::film_size(ImVec2 size) const { return filming() ? ImVec2{static_cast<float>(Recorder::kWidth), static_cast<float>(Recorder::kHeight)} : size; }

void App::film_picture() {
    if (filming()) film_->picture(renderer_.drawn(), seconds_of(frame_at_));
}

void App::film_switch() {
    if (icon_switch({filming() ? Icon::Halt : Icon::Record, filming() ? "stop (F9)" : "record (F9)", "A film in HD of what is seen here, a minute at most.\nIt is copied when it ends: paste it into a chat."}, filming())) film_now();
}

void App::film_line(ImVec2 at, ImVec2 size) {   // over the view, not in the film
    const bool on = filming();
    if (!on && !film_ && film_note_.empty()) return;
    char time[16];
    const int seconds = on ? static_cast<int>(film_->seconds()) : 0;
    std::snprintf(time, sizeof time, "%d:%02d", seconds / 60, seconds % 60);
    const std::string said = on ? time : film_ ? "\xe2\x80\xa6" : film_note_;
    const float high = std::round(ImGui::GetFrameHeight()), pad = px(10), dot = px(5);
    const bool folder = !on && !film_ && !film_kept_.empty();
    const auto text = ImGui::CalcTextSize(said.c_str());
    const float across = std::round(pad * 2 + text.x + (on ? dot * 2 + px(8) : 0) + (folder ? px(40) : 0)), top = at.y + px(8);
    const ImVec2 lo{std::round(at.x + (size.x - across) / 2), std::round(top)}, hi{lo.x + across, lo.y + high + px(8)};
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(lo, hi, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 215), px(4));
    float x = lo.x + pad;
    if (on) {
        draw->AddCircleFilled({x + dot, (lo.y + hi.y) / 2}, dot, kRecording);
        x += dot * 2 + px(8);
    }
    draw->AddText({x, std::round((lo.y + hi.y - text.y) / 2)}, on ? kText : film_kept_.empty() ? kWarn : kText, said.c_str());
    if (!folder) return;
    ImGui::SetCursorScreenPos({x + text.x + px(8), lo.y + px(4)});
    if (icon_button({Icon::Folder, "open the folder"})) ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + film_kept_.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

}  // namespace catalog
