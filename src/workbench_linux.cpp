// The workbench window on Linux: SDL 3 opens it and Dear ImGui draws it, on the graphics card or, with
// SDL_RENDER_DRIVER=software, on the processor. A program beside UzAsset3D, which `UzAsset3D workbench` starts, so that
// UzAsset3D itself needs no window system. It draws only when something happened.
#include "uzasset/workbench.hpp"
#include "uzasset/workbench_model.hpp"

#include <SDL3/SDL.h>
#include <fontconfig/fontconfig.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_internal.h>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace uzasset {
namespace {
using namespace workbench;

constexpr char kTitle[] = "UzAsset3D Workbench";
constexpr std::size_t kDrawnFaces = 4'000'000; // of the UV view: about as many as it still draws at once
constexpr int kForcedClose = 124;              // exit code when a job did not end in time, as of timeout(1)

[[noreturn]] void refuse(const char* what) { throw std::runtime_error(std::string(what) + ": " + SDL_GetError()); }

ImU32 colour(std::uint32_t rgb) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, 255); }

// The file of the font this desktop writes its menus with or, with `character`, of one that has it.
std::string font_file(ImWchar character = 0) {
    std::string file;
    FcPattern* wanted = FcPatternCreate();
    for (const char* family : {"Segoe UI", "Noto Sans", "sans-serif"})
        FcPatternAddString(wanted, FC_FAMILY, reinterpret_cast<const FcChar8*>(family));
    FcPatternAddBool(wanted, FC_VARIABLE, FcFalse);
    if (character) {
        FcCharSet* set = FcCharSetCreate();
        FcCharSetAddChar(set, character);
        FcPatternAddCharSet(wanted, FC_CHARSET, set);
        FcCharSetDestroy(set);
    }
    FcConfigSubstitute(nullptr, wanted, FcMatchPattern);
    FcDefaultSubstitute(wanted);
    FcResult result;
    if (FcPattern* found = FcFontMatch(nullptr, wanted, &result)) {
        FcChar8* name = nullptr;
        FcCharSet* has = nullptr;
        if (FcPatternGetString(found, FC_FILE, 0, &name) == FcResultMatch &&
            (!character || (FcPatternGetCharSet(found, FC_CHARSET, 0, &has) == FcResultMatch && FcCharSetHasChar(has, character))))
            file = reinterpret_cast<const char*>(name);
        FcPatternDestroy(found);
    }
    FcPatternDestroy(wanted);
    return file;
}

// A text that grows while it is edited.
bool edit(const char* id, std::string& text, ImVec2 size, ImGuiInputTextFlags flags = 0) {
    const auto grow = [](ImGuiInputTextCallbackData* data) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto& own = *static_cast<std::string*>(data->UserData);
            own.resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = own.data();
        }
        return 0;
    };
    return ImGui::InputTextMultiline(id, text.data(), text.size() + 1, size, flags | ImGuiInputTextFlags_CallbackResize, grow, &text);
}

class Window final : public Model {
public:
    explicit Window(const WorkbenchOptions& options) : Model(options.input) {}
    ~Window() override {
        shutdown();
        if (ImGui::GetCurrentContext()) {
            if (picture_) SDL_DestroyTexture(picture_);
            if (renderer_) ImGui_ImplSDLRenderer3_Shutdown();
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext();
        }
        if (renderer_) SDL_DestroyRenderer(renderer_);
        if (window_) SDL_DestroyWindow(window_);
        SDL_Quit();
    }

    int run() {
        open_window();
        update_status();
        open_input();
        // A text cursor blinks and a pressed button repeats: a second picture follows each one that something caused.
        for (int more = 2;;) {
            const bool typing = ImGui::GetIO().WantTextInput;
            SDL_Event event;
            if (more > 0 ? SDL_PollEvent(&event) : typing ? SDL_WaitEventTimeout(&event, 400) : SDL_WaitEvent(&event)) {
                do {
                    if (event.type == SDL_EVENT_QUIT) return 0;
                    handle(event);
                    // A key is drawn with the modifiers it was pressed with, even if they are up again by now.
                } while (event.type != SDL_EVENT_KEY_DOWN && SDL_PollEvent(&event));
                more = 2;
            }
            if (leave_) return 0;
            const auto flags = SDL_GetWindowFlags(window_);
            if (!hidden_ && flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) { more = 0; continue; }
            frame();
            // Dear ImGui takes keys that came together one picture at a time.
            more = ImGui::GetCurrentContext()->InputEventsQueue.empty() && !ImGui::IsAnyMouseDown() ? more - 1 : std::max(more, 1);
        }
    }

private:
    SDL_Window* window_{};
    SDL_Renderer* renderer_{};
    SDL_Texture* picture_{};               // The UV view as last painted.
    std::vector<std::uint32_t> pixels_;
    UvCanvas canvas_;
    Uint32 job_done_{}, answered_{};       // Events of the worker and of the file dialogs.
    bool hidden_{}, leave_{}, shut_down_{}, asking_{};
    bool stale_{true}, fitted_{true};      // The UV view must be painted; nobody moved it since it was last fitted.
    std::string status_, details_, missing_;
    std::vector<std::string> job_texts_, channel_texts_, material_texts_;
    std::vector<std::pair<std::wstring, std::optional<std::uint32_t>>> materials_;
    std::vector<std::size_t> faces_;       // Rows of the list: indices into report.faces, ascending triangle.
    std::optional<std::size_t> job_row_, face_row_;
    std::size_t material_row_{}, channel_row_{};
    bool show_face_{}, show_job_{}, started_{};
    bool form_{};                          // Submission form (operation, sources, parameters).
    std::size_t form_operation_{};
    std::string form_request_, form_hint_;
    fs::path catalog_;                     // UzCatalog, when it is beside this program or in PATH.

    // ---- the window

    void open_window() {
        hidden_ = test_value(L"UZASSET_TEST_HIDDEN").has_value(); // Test hook: the window is never shown.
        SDL_SetAppMetadata(kTitle, nullptr, "uzasset3d-workbench");
        SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
        if (!SDL_Init(SDL_INIT_VIDEO)) refuse("there is no screen to open the workbench on");
        if (const char* wanted = SDL_GetHint(SDL_HINT_RENDER_DRIVER); wanted && std::string_view(wanted) == SDL_SOFTWARE_RENDERER) {
            // Nothing of it on the card, not even its last step. On Wayland SDL can take that step through OpenGL only,
            // which Mesa does on the processor when it is asked to.
            if (std::string_view(SDL_GetCurrentVideoDriver()) == "wayland") setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
            else SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
        }
        job_done_ = SDL_RegisterEvents(2);
        answered_ = job_done_ + 1;
        wake_with([type = job_done_] { SDL_Event event{}; event.type = type; SDL_PushEvent(&event); });
        const float content = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        const float larger = SDL_GetPrimaryDisplay() && content > 0 ? content : 1.f;
        window_ = SDL_CreateWindow(kTitle, static_cast<int>(1200 * larger), static_cast<int>(800 * larger),
                                   SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
        if (!window_) refuse("the workbench window could not be made");
        renderer_ = SDL_CreateRenderer(window_, nullptr);
        if (!renderer_) renderer_ = SDL_CreateRenderer(window_, SDL_SOFTWARE_RENDERER);
        if (!renderer_) refuse("nothing here can draw the workbench window");
        SDL_SetRenderVSync(renderer_, 1); // Where there is none, only what happens causes pictures all the same.

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        const auto file = font_file();
        if (file.empty() || !io.Fonts->AddFontFromFileTTF(file.c_str())) io.Fonts->AddFontDefault();
        set_scale();
        ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
        ImGui_ImplSDLRenderer3_Init(renderer_);
        canvas_.limit = kDrawnFaces;
        find_catalog();
        SDL_SetWindowMinimumSize(window_, static_cast<int>(800 * larger), static_cast<int>(520 * larger));
        if (!hidden_) SDL_ShowWindow(window_);
    }

    // Everything is counted in pixels, also where the system counts in larger points.
    void set_scale() {
        const float scale = std::max(SDL_GetWindowDisplayScale(window_), 1.f);
        auto& style = ImGui::GetStyle();
        style = ImGuiStyle();
        const auto set = [&](std::initializer_list<ImGuiCol> all, std::uint32_t rgb, int alpha = 255) {
            for (const auto at : all) style.Colors[at] = ImGui::ColorConvertU32ToFloat4((colour(rgb) & ~IM_COL32_A_MASK) | static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
        };
        set({ImGuiCol_Text}, kUvText); set({ImGuiCol_TextDisabled}, 0x8D9599);
        set({ImGuiCol_WindowBg, ImGuiCol_PopupBg, ImGuiCol_MenuBarBg, ImGuiCol_TitleBg, ImGuiCol_TitleBgActive}, 0x2B2E30);
        set({ImGuiCol_ChildBg, ImGuiCol_FrameBg}, kUvGround); set({ImGuiCol_Border, ImGuiCol_Separator}, 0x43484B);
        set({ImGuiCol_Button}, 0x3A3F42);
        set({ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive, ImGuiCol_HeaderHovered}, 0x4A5054);
        set({ImGuiCol_Header, ImGuiCol_HeaderActive}, 0x2C6F68);
        set({ImGuiCol_CheckMark, ImGuiCol_NavCursor, ImGuiCol_ResizeGripActive, ImGuiCol_SeparatorActive}, kUvSelected); set({ImGuiCol_TextSelectedBg}, kUvSelected, 80);
        set({ImGuiCol_SeparatorHovered, ImGuiCol_ResizeGripHovered}, 0x6F777B); set({ImGuiCol_ResizeGrip}, 0x43484B); set({ImGuiCol_ScrollbarBg}, 0, 0); set({ImGuiCol_ScrollbarGrab}, 0x555C60); set({ImGuiCol_ScrollbarGrabHovered, ImGuiCol_ScrollbarGrabActive}, 0x788085);
        style.WindowPadding = {8, 8}; style.FramePadding = {7, 4}; style.ItemSpacing = {8, 5};
        style.FrameRounding = 3; style.PopupRounding = 3; style.ScrollbarSize = 12; style.ScrollbarRounding = 6; style.WindowBorderSize = 1; style.FrameBorderSize = 1;
        style.FontSizeBase = 16;
        style.ScaleAllSizes(scale);
        style.FontScaleDpi = scale;
    }

    void handle(SDL_Event& event) {
        if (event.type == job_done_) return guarded([&] { on_job_done(); });
        if (event.type == answered_) {
            const std::unique_ptr<Answer> answer(static_cast<Answer*>(event.user.data1));
            asking_ = false;
            if (!answer->error.empty()) return report_error(L"the file dialog failed: " + widen(answer->error));
            if (answer->path) guarded([&] { answer->then(*answer->path); });
            return;
        }
        if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) set_scale();
        if (event.type == SDL_EVENT_RENDER_TARGETS_RESET || event.type == SDL_EVENT_RENDER_DEVICE_RESET) stale_ = true;
        if (event.type == SDL_EVENT_DROP_FILE && !busy_) {
            const fs::path dropped = event.drop.data;
            std::error_code error;
            guarded([&] { fs::is_directory(dropped, error) ? open_store(dropped) : start_load(dropped); });
        }
        if (event.type == SDL_EVENT_MOUSE_MOTION) {
            const float density = SDL_GetWindowPixelDensity(window_);
            event.motion.x *= density;
            event.motion.y *= density;
        }
        ImGui_ImplSDL3_ProcessEvent(&event);
    }

    void frame() {
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        auto& io = ImGui::GetIO();
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(window_, &width, &height);
        io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
        io.DisplayFramebufferScale = {1, 1};
        cover_missing();
        ImGui::NewFrame();
        guarded([&] { draw(); });
        ImGui::ErrorRecoveryTryToRecoverState(&start_);
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer_, 0x2B, 0x2E, 0x30, 255);
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        SDL_RenderPresent(renderer_);
    }

    ImGuiErrorRecoveryState start_;

    // Characters of `text` that the font lacks come from another font of the system, as Windows links them.
    void cover(const std::string& text) { if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0xC8; })) missing_ += text; }
    void cover_missing() {
        if (missing_.empty()) return;
        auto& fonts = *ImGui::GetIO().Fonts;
        int added = 0;
        for (const wchar_t c : widen(std::exchange(missing_, {}))) {
            const auto character = static_cast<ImWchar>(c);
            if (static_cast<std::uint32_t>(c) != character || character < 0x250 || fonts.Fonts[0]->IsGlyphInFont(character)) continue;
            ImFontConfig more;
            more.MergeMode = true;
            if (const auto file = font_file(character); !file.empty() && ++added <= 4) fonts.AddFontFromFileTTF(file.c_str(), 0, &more);
        }
    }

    // ---- what the model asks of its window

    void update_commands() override {} // Every picture asks what is possible.
    void update_status() override {
        status_ = narrow(status_text());
        cover(status_);
    }
    void report_error(const std::wstring& text) noexcept override {
        try {
            message_ = L"Error: " + text;
            update_status();
        } catch (...) {
        }
    }
    void show_details(const std::wstring& text) override {
        details_ = narrow(text);
        std::erase(details_, '\r');
        cover(details_);
    }
    std::optional<std::size_t> selected_face() const override { return canvas_.selected; }
    std::optional<std::size_t> selected_job_index() const override { return job_row_; }

    void show_document() override {
        canvas_.set_mesh(&document_->loaded.mesh, &document_->report);
        fitted_ = stale_ = true;
        materials_ = material_rows();
        for (const auto& row : materials_) material_texts_.push_back(narrow(row.first));
        show_channels();
        show_faces();
        const auto name = document_->path.filename().string();
        SDL_SetWindowTitle(window_, (std::string(kTitle) + " - " + name).c_str());
    }
    void clear_document() override {
        canvas_.set_mesh(nullptr, nullptr); // Before the borrowed data goes away.
        fitted_ = stale_ = true;
        document_.reset();
        material_.reset();
        materials_.clear();
        material_texts_.clear();
        material_row_ = 0;
        show_channels();
        show_faces();
        if (window_) SDL_SetWindowTitle(window_, kTitle);
    }
    void show_jobs() override {
        job_row_.reset();
        job_texts_.clear();
        for (const auto& job : jobs_) job_texts_.push_back(narrow(job_row_text(job)));
    }
    void select_job_row(const std::string& id) override {
        job_row_.reset();
        for (std::size_t i = 0; i < jobs_.size(); ++i) if (jobs_[i].id == id) job_row_ = i;
        show_job_ = job_row_.has_value();
    }

    void show_channels() {
        canvas_.background = nullptr;
        list_channels();
        channel_texts_.assign(1, "Checker");
        for (const auto& channel : channels_) channel_texts_.push_back(narrow(channel_text(channel)));
        channel_row_ = 0;
        stale_ = true;
    }
    void show_faces() {
        faces_ = list_faces(SIZE_MAX);
        shown_ = faces_.size();
        find_face_row();
    }
    void find_face_row() { // of the selected triangle
        face_row_.reset();
        if (!document_ || !canvas_.selected) return;
        const auto at = std::lower_bound(faces_.begin(), faces_.end(), *canvas_.selected, [&](std::size_t row, std::size_t triangle) { return document_->report.faces[row].triangle < triangle; });
        if (at != faces_.end() && document_->report.faces[*at].triangle == *canvas_.selected) face_row_ = static_cast<std::size_t>(at - faces_.begin());
        show_face_ = face_row_.has_value();
    }

    void choose_material(std::size_t row) {
        material_row_ = row;
        material_ = materials_[row].second;
        canvas_.set_material(material_);
        fitted_ = true;
        show_channels();
        show_faces();
        update_status();
    }
    // An image that could not be decoded shows the reason in the status bar and keeps the checker.
    void show_channel(std::size_t row) {
        canvas_.background = nullptr;
        channel_row_ = choose_channel(row) ? row : 0;
        if (channel_row_ && background_.width) canvas_.background = &background_;
        stale_ = true;
        update_status();
    }
    void select(std::optional<std::size_t> triangle) { // in the UV view
        canvas_.select(triangle);
        stale_ = true;
        find_face_row();
        update_status();
    }
    void fit() {
        canvas_.fit();
        fitted_ = stale_ = true;
    }

    // ---- file dialogs

    struct Answer {
        Uint32 event{};
        std::function<void(const fs::path&)> then;
        std::optional<fs::path> path;
        std::string error;
    };
    static void SDLCALL answer(void* user, const char* const* files, int) {
        auto* const answer = static_cast<Answer*>(user);
        if (!files) answer->error = SDL_GetError();
        else if (*files && **files) answer->path = fs::path(*files); // zenity gives an empty name when it is cancelled
        SDL_Event event{};
        event.type = answer->event;
        event.user.data1 = answer;
        if (!SDL_PushEvent(&event)) delete answer;
    }
    void ask_file(std::initializer_list<SDL_DialogFileFilter> filters, std::function<void(const fs::path&)> then) {
        if (hidden_ || asking_) return; // hidden test runs never open a dialog
        asking_ = true;
        static std::vector<SDL_DialogFileFilter> kept; // until the answer: one dialog at a time
        kept = filters;
        SDL_ShowOpenFileDialog(&answer, new Answer{answered_, std::move(then), {}, {}}, window_, kept.data(), static_cast<int>(kept.size()), nullptr, false);
    }
    void ask_folder(std::function<void(const fs::path&)> then) {
        if (hidden_ || asking_) return;
        asking_ = true;
        SDL_ShowOpenFolderDialog(&answer, new Answer{answered_, std::move(then), {}, {}}, window_, nullptr, false);
    }

    // ---- commands

    bool idle(const wchar_t* before) {
        if (!busy_) return true;
        message_ = std::wstring(L"Busy: wait for the current job before ") + before;
        update_status();
        return false;
    }
    void open_asset() {
        if (!busy_) ask_file({{"glTF assets", "glb;gltf"}}, [this](const fs::path& path) { start_load(path); });
    }
    void browse_store() {
        if (busy_) return;
        if (const auto folder = test_value(L"UZASSET_TEST_OPEN_STORE")) open_store(fs::path(*folder));
        else ask_folder([this](const fs::path& path) { open_store(path); });
    }
    // The root folder of the sources first, then the folder of the store.
    void browse_service() {
        if (!idle(L"opening a writable job service")) return;
        const auto store = [this](const fs::path& root) {
            if (const auto value = test_value(L"UZASSET_TEST_SERVICE_STORE")) return open_service(root, fs::path(*value));
            message_ = L"Service root " + root.wstring() + L"; now choose the folder of the job store";
            update_status();
            ask_folder([this, root](const fs::path& path) { open_service(root, path); });
        };
        if (const auto value = test_value(L"UZASSET_TEST_SERVICE_ROOT")) return store(fs::path(*value));
        message_ = L"Choose the root folder of the sources, then the folder of the job store";
        update_status();
        ask_folder(store);
    }
    void open_form() {
        if (!idle(L"submitting")) return;
        if (!service_) {
            message_ = L"Error: open a writable job service first";
            return update_status();
        }
        if (!form_) fill_form();
        form_ = true;
    }
    void fill_form() {
        const auto [request, hint] = submission_template(ops::registry()[form_operation_]);
        form_request_ = request;
        form_hint_ = hint;
        std::erase(form_hint_, '\r');
        cover(form_hint_);
    }
    void submit_form() {
        try {
            auto spec = nlohmann::json::parse(form_request_);
            spec["operation"] = ops::registry()[form_operation_].name;
            submit_spec(spec);
            form_ = false;
        } catch (const std::exception& failure) {
            form_hint_ = std::string("Refused: ") + failure.what();
        }
    }
    void compare() {
        if (!idle(L"comparing captures")) return;
        ask_file({{"PNG capture", "png"}}, [this](const fs::path& first) {
            message_ = L"Compare " + first.filename().wstring() + L" with: choose the reference";
            update_status();
            ask_file({{"PNG capture", "png"}}, [this, first](const fs::path& second) { compare_captures(first, second, {}); });
        });
    }

    // The 3D view of the loaded file: UzCatalog, beside this program, where its own build puts it, or in PATH.
    void find_catalog() {
        std::error_code error;
        const auto own = executable_path().parent_path();
        std::vector<fs::path> places{own / "UzCatalog", own / "catalog/Release/UzCatalog"};
        if (const char* path = std::getenv("PATH"))
            for (std::string_view rest = path; !rest.empty();) {
                const auto end = std::min(rest.find(':'), rest.size());
                if (end) places.push_back(fs::path(rest.substr(0, end)) / "UzCatalog");
                rest.remove_prefix(std::min(end + 1, rest.size()));
            }
        for (const auto& place : places) if (fs::is_regular_file(place, error) && ::access(place.c_str(), X_OK) == 0) { catalog_ = place; return; }
    }
    void open_catalog() {
        if (!document_ || catalog_.empty()) return;
        const auto program = catalog_.string(), file = document_->path.string();
        const char* const arguments[] = {program.c_str(), "--model", file.c_str(), nullptr};
        const auto properties = SDL_CreateProperties();
        SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, const_cast<char**>(arguments));
        SDL_SetBooleanProperty(properties, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true); // It outlives this window.
        SDL_Process* const started = SDL_CreateProcessWithProperties(properties);
        SDL_DestroyProperties(properties);
        message_ = started ? L"UzCatalog opened with " + document_->path.filename().wstring() : L"Error: UzCatalog did not start: " + widen(SDL_GetError());
        if (started) SDL_DestroyProcess(started);
        update_status();
    }

    // ---- the picture

    void draw() {
        ImGui::ErrorRecoveryStoreState(&start_);
        const auto& io = ImGui::GetIO();
        const auto* const place = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(place->Pos);
        ImGui::SetNextWindowSize(place->Size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
        ImGui::Begin("workbench", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_MenuBar);
        ImGui::PopStyleVar(2);
        if (busy_) ImGui::SetMouseCursor(ImGuiMouseCursor_Progress);
        commands();

        const auto& style = ImGui::GetStyle();
        const float unit = style.FontScaleDpi, line = ImGui::GetTextLineHeight(), wrap = place->Size.x - 2 * style.WindowPadding.x;
        const float bottom = std::clamp(ImGui::CalcTextSize(status_.c_str(), nullptr, false, wrap).y, line, 3 * line) + style.ItemSpacing.y;
        const float height = std::max(ImGui::GetContentRegionAvail().y - bottom, 1.f);
        const float jobs = std::clamp(io.DisplaySize.x * .26f, 180 * unit, 360 * unit), rest = io.DisplaySize.x - jobs;
        const float left = std::max(160 * unit, std::min(std::clamp(rest * .34f, 220 * unit, 440 * unit), rest - 240 * unit));
        const auto column = [&](const char* id, float width) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, 0);
            ImGui::BeginChild(id, {width, height}, ImGuiChildFlags_ResizeX | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleColor();
        };
        column("jobs", jobs);
        job_column();
        ImGui::EndChild();
        ImGui::SameLine();
        column("asset", left);
        asset_column();
        ImGui::EndChild();
        ImGui::SameLine();
        uv_view({std::max(ImGui::GetContentRegionAvail().x, 32.f), height});

        ImGui::PushTextWrapPos(0);
        ImGui::PushStyleColor(ImGuiCol_Text, message_.starts_with(L"Error") ? colour(kUvDefect) : colour(kUvText));
        ImGui::TextUnformatted(status_.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::End();
        if (form_) form(unit);
    }

    // The menu, the buttons under it and the keys of both.
    void commands() {
        struct Command { const char* text; const char* keys; ImGuiKeyChord chord; bool possible; std::function<void()> run; };
        const bool loaded = document_ != nullptr;
        const Command open{"Open GLB/glTF...", "Ctrl+O", ImGuiMod_Ctrl | ImGuiKey_O, !busy_, [&] { open_asset(); }};
        const Command again{"Reload", "F5", ImGuiKey_F5, !busy_ && !path_.empty(), [&] { reload(); }};
        const Command whole{"Fit UV View", "Ctrl+0", ImGuiMod_Ctrl | ImGuiKey_0, loaded, [&] { fit(); }};
        const Command look{"Open in UzCatalog (3D)", "Ctrl+P", ImGuiMod_Ctrl | ImGuiKey_P, loaded && !catalog_.empty(), [&] { open_catalog(); }};
        const Command file[] = {{"Open Job Store...", nullptr, 0, !busy_, [&] { browse_store(); }},
                                {"Open Selected Job Result", nullptr, 0, !busy_ && job_row_, [&] { open_selected_job(); }},
                                {},
                                {"Open Writable Job Service...", nullptr, 0, !busy_, [&] { browse_service(); }},
                                {"Submit Operation...", nullptr, 0, !busy_, [&] { open_form(); }},
                                {"Cancel Submitted Job", nullptr, 0, busy_ && job_kind_ == JobKind::submit, [&] { cancel_submission(); }},
                                {"Repair Selected UV Face", nullptr, 0, !busy_, [&] { repair_selected_face(); }},
                                {},
                                {"Compare Capture With Reference...", nullptr, 0, !busy_, [&] { compare(); }},
                                {}};
        const Command* chosen = nullptr;
        const auto item = [&](const Command& c) {
            if (!c.text) ImGui::Separator();
            else if (ImGui::MenuItem(c.text, c.keys, false, c.possible)) chosen = &c;
        };
        if (ImGui::BeginMenuBar()) {
            if (ImGui::BeginMenu("File")) {
                item(open);
                item(again);
                ImGui::Separator();
                for (const auto& c : file) item(c);
                if (ImGui::MenuItem("Exit")) leave_ = true;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("View")) {
                item(whole);
                item(look);
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }
        const std::pair<const char*, const Command*> buttons[] = {{"Open", &open}, {"Reload", &again}, {"Fit UV", &whole}, {"3D", &look}};
        for (const auto& [name, c] : buttons) {
            ImGui::BeginDisabled(!c->possible);
            if (ImGui::Button(name)) chosen = c;
            ImGui::EndDisabled();
            if (c == &look && catalog_.empty()) ImGui::SetItemTooltip("UzCatalog was not found beside this program or in PATH");
            else ImGui::SetItemTooltip("%s (%s)", c->text, c->keys);
            ImGui::SameLine();
            if (c->possible && ImGui::Shortcut(c->chord, ImGuiInputFlags_RouteGlobal)) chosen = c;
        }
        ImGui::NewLine();
        if (chosen) guarded(chosen->run);
    }

    // A list of `count` rows, of which only those in sight cost anything. The row that was clicked or stepped to.
    template <class Text>
    std::optional<std::size_t> list(const char* id, float height, std::size_t count, std::optional<std::size_t> chosen, bool* show, const Text& text) {
        std::optional<std::size_t> hit;
        if (ImGui::BeginChild(id, {-FLT_MIN, height}, ImGuiChildFlags_FrameStyle, ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(std::min<std::size_t>(count, INT_MAX)));
            if (show && *show && chosen) clipper.IncludeItemByIndex(static_cast<int>(*chosen));
            while (clipper.Step())
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    const auto index = static_cast<std::size_t>(row);
                    ImGui::PushID(row);
                    if (ImGui::Selectable(text(index).c_str(), chosen == index, ImGuiSelectableFlags_SelectOnNav)) hit = index;
                    ImGui::PopID();
                    if (show && *show && chosen == index) { ImGui::SetScrollHereY(); *show = false; }
                }
        }
        ImGui::EndChild();
        return hit;
    }

    void job_column() {
        const float line = ImGui::GetTextLineHeightWithSpacing(), rows = std::max(ImGui::GetContentRegionAvail().y - 3 * line - 3 * ImGui::GetStyle().ItemSpacing.y, 60.f);
        ImGui::TextUnformatted("Registered operations");
        list("operations", rows * .24f, ops::registry().size(), std::nullopt, nullptr, [](std::size_t i) { return ops::registry()[i].name + " v" + std::to_string(ops::registry()[i].version); });
        ImGui::TextUnformatted(store_.empty() ? "Jobs (no store open)" : ("Jobs in " + store_.filename().string() + " (" + std::to_string(jobs_.size()) + ")").c_str());
        if (const auto row = list("job list", rows * .30f, job_texts_.size(), job_row_, &show_job_, [&](std::size_t i) { return job_texts_[i]; }); row && row != job_row_) {
            job_row_ = row;
            guarded([&] { show_selected_job(); });
        } else if (job_row_ && !busy_ && ImGui::IsMouseDoubleClicked(0) && row) {
            guarded([&] { open_selected_job(); });
        }
        ImGui::TextUnformatted("Details");
        edit("##details", details_, {-FLT_MIN, -FLT_MIN}, ImGuiInputTextFlags_ReadOnly);
    }

    void asset_column() {
        const auto combo = [](const char* id, const std::vector<std::string>& texts, std::size_t chosen, bool possible) {
            std::optional<std::size_t> hit;
            ImGui::BeginDisabled(!possible);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo(id, chosen < texts.size() ? texts[chosen].c_str() : "")) {
                for (std::size_t i = 0; i < texts.size(); ++i) {
                    if (ImGui::Selectable(texts[i].c_str(), i == chosen)) hit = i;
                    if (i == chosen) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            return hit;
        };
        ImGui::TextUnformatted("Material");
        if (const auto row = combo("##material", material_texts_, material_row_, document_ != nullptr)) guarded([&] { choose_material(*row); });
        ImGui::TextUnformatted("UV background (texture channel of the material)");
        if (const auto row = combo("##channel", channel_texts_, channel_row_, document_ && !channels_.empty())) guarded([&] { show_channel(*row); });
        ImGui::TextUnformatted("Diagnostic faces");
        const auto text = [&](std::size_t i) { return narrow(row_text(document_->report.faces[faces_[i]])); };
        if (std::exchange(started_, true) == false) ImGui::SetNextWindowFocus(); // Its keys work from the start.
        if (const auto row = list("faces", -FLT_MIN, faces_.size(), face_row_, &show_face_, text)) {
            canvas_.select(document_->report.faces[faces_[*row]].triangle);
            face_row_ = row;
            stale_ = true;
            update_status();
        }
    }

    void uv_view(ImVec2 size) {
        const int width = std::max(static_cast<int>(size.x), 1), height = std::max(static_cast<int>(size.y), 1);
        const ImVec2 at = ImFloor(ImGui::GetCursorScreenPos()), end{at.x + static_cast<float>(width), at.y + static_cast<float>(height)};
        ImGui::InvisibleButton("UV view", {static_cast<float>(width), static_cast<float>(height)}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_EnableNav);
        const auto id = ImGui::GetItemID();
        const auto& io = ImGui::GetIO();
        const UvCanvas::Point mouse{io.MousePos.x - at.x, io.MousePos.y - at.y};
        if (canvas_.width != width || canvas_.height != height) {
            canvas_.width = width;
            canvas_.height = height;
            if (fitted_) canvas_.fit();
            stale_ = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (io.MouseWheel != 0) { canvas_.zoom(mouse, io.MouseWheel); fitted_ = false; stale_ = true; }
            if (ImGui::IsMouseDoubleClicked(0)) fit();
            else if (ImGui::IsMouseClicked(0)) select(canvas_.pick(mouse));
        }
        if (ImGui::IsItemActive() && (ImGui::IsMouseDown(1) || ImGui::IsMouseDown(2)) && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
            canvas_.pan(io.MouseDelta.x, io.MouseDelta.y);
            fitted_ = false;
            stale_ = true;
        }
        const bool focused = ImGui::IsItemFocused();
        if (focused) { // Its keys, which the interface would else move the focus with.
            for (const auto key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Home, ImGuiKey_Escape}) ImGui::SetKeyOwner(key, id);
            const auto pressed = [&](ImGuiKey key) { return ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, id); };
            const bool forward = pressed(ImGuiKey_RightArrow) || pressed(ImGuiKey_DownArrow);
            if (forward || pressed(ImGuiKey_LeftArrow) || pressed(ImGuiKey_UpArrow)) if (const auto face = canvas_.step(forward)) select(face);
            if (pressed(ImGuiKey_Escape)) select(std::nullopt);
            if (pressed(ImGuiKey_Home) || (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))) fit();
        }
        if (stale_) paint();
        auto& to = *ImGui::GetWindowDrawList();
        if (picture_) to.AddImage(reinterpret_cast<ImTextureID>(picture_), at, end);
        const float margin = 8 * ImGui::GetStyle().FontScaleDpi;
        to.PushClipRect(at, end, true);
        to.AddText(nullptr, 0, {at.x + margin, at.y + margin}, colour(kUvText), uv_status_.c_str(), nullptr, static_cast<float>(width) - 2 * margin);
        if (canvas_.visible.empty()) {
            static const std::string none = narrow(kNoUvFaces);
            const auto text = ImGui::CalcTextSize(none.c_str());
            to.AddText({(at.x + end.x - text.x) / 2, (at.y + end.y - text.y) / 2}, colour(kUvText), none.c_str());
        }
        to.PopClipRect();
        if (focused) to.AddRect({at.x + 2, at.y + 2}, {end.x - 2, end.y - 2}, colour(kUvSelected));
    }

    std::string uv_status_;

    void paint() {
        stale_ = false;
        uv_status_ = narrow(canvas_.status());
        paint_uv_canvas(canvas_, pixels_);
        if (picture_ && (picture_->w != canvas_.width || picture_->h != canvas_.height)) SDL_DestroyTexture(std::exchange(picture_, nullptr));
        if (!picture_) {
            picture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, canvas_.width, canvas_.height);
            if (!picture_) refuse("no picture for the UV view");
            SDL_SetTextureBlendMode(picture_, SDL_BLENDMODE_NONE);
            SDL_SetTextureScaleMode(picture_, SDL_SCALEMODE_NEAREST);
        }
        SDL_UpdateTexture(picture_, nullptr, pixels_.data(), canvas_.width * 4);
    }

    void form(float unit) {
        ImGui::SetNextWindowSize({640 * unit, 540 * unit}, ImGuiCond_Appearing);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {.5f, .5f});
        if (ImGui::Begin("Submit Operation", &form_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
            const auto& operations = ops::registry();
            ImGui::TextUnformatted("Operation");
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##operation", operations[form_operation_].name.c_str())) {
                for (std::size_t i = 0; i < operations.size(); ++i)
                    if (ImGui::Selectable(operations[i].name.c_str(), i == form_operation_)) { form_operation_ = i; fill_form(); }
                ImGui::EndCombo();
            }
            const float line = ImGui::GetTextLineHeightWithSpacing(), rows = ImGui::GetContentRegionAvail().y - 2 * line - ImGui::GetFrameHeightWithSpacing() - ImGui::GetStyle().ItemSpacing.y;
            ImGui::TextUnformatted("Request (JSON: sources and parameters)");
            edit("##request", form_request_, {-FLT_MIN, rows * .6f});
            ImGui::TextUnformatted("Parameter hints");
            edit("##hints", form_hint_, {-FLT_MIN, rows * .4f}, ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
            if (ImGui::Button("Submit", {-FLT_MIN, 0})) submit_form();
        }
        ImGui::End();
    }

    // Never leave close blocked on a job that cannot be cancelled.
    void shutdown() noexcept {
        if (shut_down_) return;
        shut_down_ = true;
        stop_jobs();
        if (!wait_for_jobs(std::chrono::seconds(3))) { // Import owns no source writes.
            std::fputs("UzAsset3D: forced-close-abandoned-worker\n", stderr);
            std::_Exit(kForcedClose);
        }
        close_service();
    }
};

} // namespace

int run_workbench(const WorkbenchOptions& options) {
    Window window(options);
    return window.run();
}

} // namespace uzasset

int main(int argc, char** argv) {
    try {
        uzasset::WorkbenchOptions options;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--renderer") throw std::invalid_argument("--renderer is for the 3D preview, which runs on Windows only");
            if (argument.starts_with("--")) throw std::invalid_argument("Unknown option: " + argument);
            if (!options.input.empty() || argument.empty()) throw std::invalid_argument("workbench accepts one input path");
            options.input = argument;
        }
        return uzasset::run_workbench(options);
    } catch (const std::exception& error) { // as UzAsset3D says it
        std::cerr << nlohmann::json({{"schema_version", 1}, {"error", {{"code", "inspection_error"}, {"message", error.what()}}}})
                         .dump(-1, ' ', true, nlohmann::json::error_handler_t::replace) << '\n';
        return 1;
    }
}
