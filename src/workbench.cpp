#include "uzasset/workbench.hpp"
#include "uzasset/assembly.hpp"
#include "uzasset/uv_view.hpp"
#include "uzasset/workbench_model.hpp"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' " \
    "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace uzasset {
namespace {
using namespace workbench;

constexpr wchar_t kClassName[] = L"UzAsset3DWorkbench";
constexpr wchar_t kSubmitClassName[] = L"UzAsset3DSubmitForm";
// The docked 3D pane (the preview child process embeds its window here; preview.cpp validates this class name) and
// the splitter between it and the UV view.
constexpr wchar_t kPaneClassName[] = L"UzAsset3DPreviewPane";
constexpr wchar_t kSplitterClassName[] = L"UzAsset3DSplitter";
constexpr int kFormOperationId = 1201, kFormRequestId = 1202, kFormHintId = 1203, kFormSubmitId = 1204,
              kFormOperationLabelId = 1205, kFormRequestLabelId = 1206, kFormHintLabelId = 1207;
constexpr wchar_t kTitle[] = L"UzAsset3D Workbench";
constexpr int kToolbarId = 1000, kOpenId = 1001, kReloadId = 1002, kFitId = 1003, kPreviewId = 1004,
              kMaterialId = 1005, kFaceListId = 1006, kStatusId = 1007, kUvId = 1008,
              kMaterialLabelId = 1009, kFaceLabelId = 1010, kOpsLabelId = 1011, kOpsListId = 1012,
              kJobsLabelId = 1013, kJobsListId = 1014, kDetailsId = 1015, kOpenStoreId = 1016, kOpenJobId = 1017,
              kServiceId = 1018, kSubmitId = 1019, kCancelSubmitId = 1020, kRepairFaceId = 1021,
              kCameraLabelId = 1022, kCameraId = 1023, kCaptureId = 1024, kCompareId = 1025,
              kChannelLabelId = 1026, kChannelId = 1027, kOrbitLeftId = 1028, kOrbitRightId = 1029, kOrbitUpId = 1030,
              kOrbitDownId = 1031, kZoomInId = 1032, kZoomOutId = 1033, kCameraResetId = 1034,
              kSplitterId = 1035, kPaneId = 1036, kClosePreviewId = 1037, kDetailsLabelId = 1038,
              kRendererId = 1101, kExitId = 1102;
constexpr std::size_t kMaxReceiptBytes = 16u << 20; // A capture receipt read back for the summary.
constexpr UINT kJobDone = WM_APP + 1;
constexpr UINT kUvSelection = WM_APP + 42;
// Test hook (UZASSET_TEST_HIDDEN runs only): focus the control whose ID is wParam, so a harness can qualify keyboard
// focus by window messages without touching the user's keyboard.
constexpr UINT kTestFocus = WM_APP + 70;
constexpr std::size_t kMaxRows = 5000; // Diagnostic faces listed.
constexpr LPARAM kAllMaterials = -1;

// Quoting that CommandLineToArgvW and the CRT parse back to the exact argument.
std::wstring quote(const std::wstring& argument) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') { ++backslashes; continue; }
        if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
        else out.append(backslashes, L'\\');
        out += c;
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    return out + L'"';
}

struct Handle {
    HANDLE value{};
    Handle() = default;
    explicit Handle(HANDLE h) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
    HANDLE release() { return std::exchange(value, nullptr); }
};

// Removes a folder this process created; never called with a user path.
void remove_owned(const fs::path& folder) noexcept {
    if (folder.empty()) return;
    std::error_code error;
    fs::remove_all(folder, error);
}

fs::path create_owned_folder() {
    const auto base = fs::temp_directory_path();
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        const auto folder = base / (L"UzAsset3D-preview-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                    std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt));
        if (CreateDirectoryW(folder.c_str(), nullptr)) return folder;
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    throw std::runtime_error("Cannot create a private preview folder under the temporary directory");
}

// The pid in an exact create_owned_folder name (UzAsset3D-preview-<pid>-<tick>-<attempt>), or 0 when the name could
// not have been produced there: canonical decimals only (no sign, no leading zero), pid 1..MAXDWORD, tick a uint64,
// attempt 0..99, checked accumulation. Anything else is not ours and is never removed.
DWORD preview_folder_pid(const std::wstring& name) {
    static constexpr std::wstring_view prefix = L"UzAsset3D-preview-";
    if (!name.starts_with(prefix)) return 0;
    static constexpr std::uint64_t limits[3] = {MAXDWORD, UINT64_MAX, 99};
    std::uint64_t parts[3]{};
    std::size_t at = prefix.size();
    for (int part = 0; part < 3; ++part) {
        const std::size_t begin = at;
        while (at < name.size() && name[at] >= L'0' && name[at] <= L'9') {
            const auto digit = static_cast<std::uint64_t>(name[at++] - L'0');
            if (parts[part] > (limits[part] - digit) / 10) return 0; // would exceed the component's range
            parts[part] = parts[part] * 10 + digit;
        }
        if (at == begin || (at - begin > 1 && name[begin] == L'0')) return 0; // empty or noncanonical
        if (part < 2 && (at >= name.size() || name[at++] != L'-')) return 0;
    }
    if (at != name.size() || parts[0] == 0) return 0;
    return static_cast<DWORD>(parts[0]);
}

// True only when no live process can still own a folder made by `pid` at `created`: the process is gone, or the pid
// now belongs to a process started after the folder (reused). Any doubt keeps the folder.
bool preview_owner_gone(DWORD pid, const FILETIME& created) {
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process.value) return GetLastError() == ERROR_INVALID_PARAMETER;
    DWORD code = 0;
    if (!GetExitCodeProcess(process.value, &code)) return false;
    if (code != STILL_ACTIVE) return true;
    FILETIME start{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process.value, &start, &exit, &kernel, &user)) return false;
    return CompareFileTime(&start, &created) > 0;
}

// Reclaims preview folders orphaned when an earlier workbench died (phase17 1.2): exact create_owned_folder names
// only, real directories only (never a reparse point), at most 256 per start; failures leave the folder.
void reclaim_orphaned_preview_folders() noexcept {
    std::error_code error;
    const auto base = fs::temp_directory_path(error);
    if (error) return;
    std::vector<fs::path> orphaned;
    for (fs::directory_iterator it(base, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end && orphaned.size() < 256; it.increment(error)) {
        const DWORD pid = preview_folder_pid(it->path().filename().wstring());
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (pid == 0 || !GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &data)) continue;
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        if (preview_owner_gone(pid, data.ftCreationTime)) orphaned.push_back(it->path());
    }
    for (const auto& folder : orphaned) remove_owned(folder);
}

struct PreviewChild {
    HANDLE process{};
    HANDLE job{};
    DWORD pid{};
    fs::path folder;
    fs::path capture;   // Nonempty: a hidden capture child writing this PNG (and its .json receipt).
    HWND view{};        // Docked preview: the child's window in the 3D pane, once it announced itself and was checked.
    bool reopen{};      // Docked preview closing for a refresh: start it again after a clean exit.
};

// Test hook: UZASSET_TEST_OPEN_STORE names the folder File > Open Job Store opens instead of showing the dialog.
std::optional<fs::path> test_store_folder() {
    wchar_t folder[1024]{};
    const DWORD length = GetEnvironmentVariableW(L"UZASSET_TEST_OPEN_STORE", folder, 1024);
    if (!length || length >= 1024) return std::nullopt;
    return fs::path(folder);
}

class Workbench final : public Model {
public:
    explicit Workbench(const WorkbenchOptions& options) : Model(options.input), renderer_(options.renderer) {}
    ~Workbench() {
        shutdown();
        if (accelerators_) DestroyAcceleratorTable(accelerators_);
        if (font_) DeleteObject(font_);
    }

    int run() {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSEXW window_class{sizeof(window_class)};
        window_class.lpfnWndProc = &Workbench::procedure;
        window_class.hInstance = instance;
        window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        window_class.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        window_class.lpszClassName = kClassName;
        if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register the workbench window class");
        for (const auto& [name, cursor] : {std::pair{kPaneClassName, IDC_ARROW}, std::pair{kSplitterClassName, IDC_SIZEWE}}) {
            WNDCLASSEXW part{sizeof(part)};
            part.lpfnWndProc = &Workbench::part_procedure;
            part.hInstance = instance;
            part.hCursor = LoadCursorW(nullptr, cursor);
            part.lpszClassName = name;
            if (!RegisterClassExW(&part) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                throw std::runtime_error("Cannot register the 3D pane classes");
        }
        // The docked preview child announces its window and hands the keyboard focus back with these messages.
        ready_message_ = RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Ready");
        focus_message_ = RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Focus");
        if (!ready_message_ || !focus_message_) throw std::runtime_error("Cannot register the 3D pane messages");

        // Test hook: UZASSET_TEST_DPI=<96..384> lays the window out as if the monitor had that DPI, so the scaling
        // path is measurable without a high-DPI display.
        if (const auto value = test_value(L"UZASSET_TEST_DPI")) {
            const auto dpi = wcstoul(value->c_str(), nullptr, 10);
            if (dpi >= 96 && dpi <= 384) test_dpi_ = static_cast<UINT>(dpi);
        }
        const UINT system_dpi = test_dpi_ ? test_dpi_ : GetDpiForSystem();
        // Test hook: UZASSET_TEST_HIDDEN keeps every window of this process hidden and never activated, so automated
        // runs never appear on or take focus from the user's desktop; the harness drives it by window messages only.
        hidden_ = test_value(L"UZASSET_TEST_HIDDEN").has_value();
        if (!CreateWindowExW(WS_EX_CONTROLPARENT | (hidden_ ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0), kClassName, kTitle,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             MulDiv(1000, system_dpi, 96), MulDiv(700, system_dpi, 96), nullptr, nullptr, instance, this) ||
            !hwnd_)
            throw std::runtime_error("Cannot create the workbench window: " + narrow_message());
        if (dpi_ != system_dpi)
            SetWindowPos(hwnd_, nullptr, 0, 0, scale(1000), scale(700), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

        const ACCEL keys[] = {{FVIRTKEY | FCONTROL, 'O', kOpenId}, {FVIRTKEY, VK_F5, kReloadId},
                              {FVIRTKEY | FCONTROL, '0', kFitId}, {FVIRTKEY | FCONTROL, 'P', kPreviewId},
                              {FVIRTKEY | FCONTROL | FSHIFT, 'P', kCaptureId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_LEFT, kOrbitLeftId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_RIGHT, kOrbitRightId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_UP, kOrbitUpId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_DOWN, kOrbitDownId},
                              {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_PLUS, kZoomInId}, {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_MINUS, kZoomOutId}};
        accelerators_ = CreateAcceleratorTableW(const_cast<ACCEL*>(keys), static_cast<int>(std::size(keys)));

        if (!hidden_) {
            ShowWindow(hwnd_, SW_SHOWDEFAULT);
            UpdateWindow(hwnd_);
            SetFocus(faces_);
        }
        open_input();

        for (;;) {
            HANDLE process = preview_.process;
            const DWORD count = process ? 1 : 0;
            const DWORD wait = MsgWaitForMultipleObjectsEx(count, count ? &process : nullptr, INFINITE,
                                                           QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (count && wait == WAIT_OBJECT_0) {
                guarded([&] { on_preview_exit(); });
                continue;
            }
            if (wait == WAIT_FAILED) return 1;
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) return static_cast<int>(message.wParam);
                const HWND window = hwnd_;
                if (window && accelerators_ && TranslateAcceleratorW(window, accelerators_, &message)) continue;
                if (window && IsDialogMessageW(window, &message)) continue;
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }

private:
    fs::path renderer_, cook_folder_, capture_output_;
    bool shut_down_{}, hidden_{};
    PreviewChild preview_;
    std::unordered_map<std::size_t, int> rows_;
    HWND form_{}, form_operation_{}, form_request_{}, form_hint_{}; // Submission form (operation, sources, parameters).
    HWND hwnd_{}, toolbar_{}, status_{}, material_label_{}, material_combo_{}, face_label_{}, faces_{}, uv_{},
         focus_{}, ops_label_{}, ops_list_{}, jobs_label_{}, jobs_list_{}, details_{}, camera_label_{}, camera_combo_{},
         channel_label_{}, channel_combo_{}, details_label_{}, splitter_{}, pane_{};
    // Docked 3D pane: the UV view's share of the width it shares with the pane (the splitter moves it), and the
    // messages of the embedded preview child (preview.cpp registers the same names).
    double split_{0.5};
    int split_shared_{};          // Width the UV view and the pane share, as last laid out.
    int drag_origin_{-1};         // Splitter drag: the grab point inside the splitter, -1 when not dragging.
    UINT ready_message_{}, focus_message_{};
    HMENU menu_{};
    HACCEL accelerators_{};
    HFONT font_{};
    UINT dpi_{96}, test_dpi_{};
    int text_height_{16};
    std::wstring last_capture_;   // Status text of the last hidden capture (published path or failure).
    // Reference camera of the 3D preview and captures (View > Orbit/Zoom): offsets from the chosen preset, reproduced
    // exactly by the cook (CookCamera yaw_deg, pitch_deg, distance_factor) and recorded in every capture receipt.
    double yaw_deg_{0}, pitch_deg_{0}, distance_factor_{1.2};

    // The camera preset the combo shows (cook_preview.hpp presets without "custom").
    std::string camera_preset() const {
        const auto row = camera_combo_ ? SendMessageW(camera_combo_, CB_GETCURSEL, 0, 0) : CB_ERR;
        if (row == CB_ERR) return "three-quarter";
        int index = 0;
        for (const char* preset : kCookCameraPresets) {
            if (std::string(preset) == "custom") continue;
            if (index++ == row) return preset;
        }
        return "three-quarter";
    }

    std::wstring camera_text() const {
        return widen(camera_preset()) + L" yaw " + number(yaw_deg_, 0) + L" pitch " + number(pitch_deg_, 0) + L" zoom " + number(distance_factor_, 3);
    }

    // The cook channel of the 3D preview: the UV background channel when one is chosen, else the full material.
    std::string cook_channel() const {
        const auto row = channel_combo_ ? SendMessageW(channel_combo_, CB_GETCURSEL, 0, 0) : CB_ERR;
        if (row == CB_ERR || row == 0 || static_cast<std::size_t>(row) > channels_.size()) return "material";
        return channels_[static_cast<std::size_t>(row) - 1].cook;
    }

    // Orbit and zoom steps: yaw wraps into -180..180, pitch stays within -85..85, the distance factor within 0.3..10.
    void orbit(double yaw, double pitch, double zoom) {
        yaw_deg_ = std::remainder(yaw_deg_ + yaw, 360.0);
        if (yaw_deg_ <= -180.0) yaw_deg_ += 360.0;
        pitch_deg_ = std::clamp(pitch_deg_ + pitch, -85.0, 85.0);
        distance_factor_ = std::clamp(distance_factor_ * zoom, 0.3, 10.0);
        message_ = L"3D camera " + camera_text() + L" (applies to the next 3D preview or capture)";
        update_status();
    }

    int scale(int value) const { return MulDiv(value, static_cast<int>(dpi_), 96); }

    std::string narrow_message() const {
        std::string out;
        for (const wchar_t c : message_) out += c < 128 ? static_cast<char>(c) : '?';
        return out;
    }

    void report_error(const std::wstring& text) noexcept override {
        try {
            message_ = L"Error: " + text;
            update_commands();
            update_status();
        } catch (...) {
            if (status_) SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Error"));
        }
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Workbench*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
            self->wake_with([hwnd] { PostMessageW(hwnd, kJobDone, 0, 0); });
        }
        if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        try {
            return self->handle(message, wparam, lparam);
        } catch (const std::exception& error) {
            self->report_error(widen(error.what()));
        } catch (...) {
            self->report_error(L"Unexpected internal error");
        }
        return message == WM_CREATE ? -1 : 0;
    }

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            create_controls();
            return 0;
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize = {scale(800), scale(520)};
            return 0;
        }
        case WM_DPICHANGED: {
            if (test_dpi_) return 0; // A forced test DPI ignores the monitor's.
            dpi_ = HIWORD(wparam);
            update_font();
            const auto* rect = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            layout();
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                const HWND focus = GetFocus();
                if (focus && IsChild(hwnd_, focus)) focus_ = focus;
            }
            break;
        case WM_SETFOCUS:
            SetFocus(focus_ && IsWindow(focus_) && IsWindowEnabled(focus_) ? focus_ : faces_);
            return 0;
        case WM_SETCURSOR:
            if (busy_ && LOWORD(lparam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
                return TRUE;
            }
            break;
        case WM_COMMAND:
            on_command(LOWORD(wparam), HIWORD(wparam), reinterpret_cast<HWND>(lparam));
            return 0;
        case kJobDone:
            on_job_done();
            return 0;
        case kUvSelection:
            on_uv_selection(static_cast<std::size_t>(wparam));
            return 0;
        case kTestFocus:
            if (hidden_)
                if (const HWND target = GetDlgItem(hwnd_, static_cast<int>(wparam))) SetFocus(target);
            return 0;
        case WM_CLOSE:
            shutdown();
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            if (uv_) uv_view_set_mesh(uv_, nullptr, nullptr);
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }

    HWND child(DWORD ex_style, const wchar_t* type, const wchar_t* text, DWORD style, int id) {
        const HWND window = CreateWindowExW(ex_style, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                            GetModuleHandleW(nullptr), nullptr);
        if (!window) throw std::runtime_error("Cannot create a workbench control");
        return window;
    }

    void create_controls() {
        dpi_ = test_dpi_ ? test_dpi_ : GetDpiForWindow(hwnd_);

        menu_ = CreateMenu();
        const HMENU file = CreatePopupMenu(), view = CreatePopupMenu();
        AppendMenuW(file, MF_STRING, kOpenId, L"&Open GLB/glTF...\tCtrl+O");
        AppendMenuW(file, MF_STRING, kReloadId, L"&Reload\tF5");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kOpenStoreId, L"Open &Job Store...");
        AppendMenuW(file, MF_STRING, kOpenJobId, L"Open Selected Job Res&ult");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kServiceId, L"Open &Writable Job Service...");
        AppendMenuW(file, MF_STRING, kSubmitId, L"&Submit Operation...");
        AppendMenuW(file, MF_STRING, kCancelSubmitId, L"&Cancel Submitted Job");
        AppendMenuW(file, MF_STRING, kRepairFaceId, L"Repair Selected UV &Face");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kCompareId, L"Co&mpare Capture With Reference...");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kRendererId, L"Choose &Renderer DLL...");
        AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(file, MF_STRING, kExitId, L"E&xit");
        AppendMenuW(view, MF_STRING, kFitId, L"&Fit UV View\tCtrl+0");
        AppendMenuW(view, MF_STRING, kPreviewId, L"3D &Preview (show or refresh in the 3D pane)\tCtrl+P");
        AppendMenuW(view, MF_STRING, kClosePreviewId, L"Clo&se 3D Preview");
        AppendMenuW(view, MF_STRING, kCaptureId, L"&Capture 3D Preview...\tCtrl+Shift+P");
        AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(view, MF_STRING, kOrbitLeftId, L"3D Orbit &Left 15 deg\tCtrl+Shift+Left");
        AppendMenuW(view, MF_STRING, kOrbitRightId, L"3D Orbit &Right 15 deg\tCtrl+Shift+Right");
        AppendMenuW(view, MF_STRING, kOrbitUpId, L"3D Orbit &Up 15 deg\tCtrl+Shift+Up");
        AppendMenuW(view, MF_STRING, kOrbitDownId, L"3D Orbit &Down 15 deg\tCtrl+Shift+Down");
        AppendMenuW(view, MF_STRING, kZoomInId, L"3D Zoom &In\tCtrl+Shift+Plus");
        AppendMenuW(view, MF_STRING, kZoomOutId, L"3D Zoom &Out\tCtrl+Shift+Minus");
        AppendMenuW(view, MF_STRING, kCameraResetId, L"3D Camera R&eset");
        AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"&File");
        AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"&View");
        SetMenu(hwnd_, menu_);

        toolbar_ = child(0, TOOLBARCLASSNAMEW, nullptr, TBSTYLE_FLAT | TBSTYLE_TOOLTIPS | CCS_TOP, kToolbarId);
        SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
        SendMessageW(toolbar_, TB_LOADIMAGES, dpi_ >= 144 ? IDB_STD_LARGE_COLOR : IDB_STD_SMALL_COLOR,
                     reinterpret_cast<LPARAM>(HINST_COMMCTRL));
        SendMessageW(toolbar_, TB_SETMAXTEXTROWS, 0, 0); // Button strings become tooltips.
        TBBUTTON buttons[] = {
            {STD_FILEOPEN, kOpenId, TBSTATE_ENABLED, BTNS_BUTTON, {}, 0,
             reinterpret_cast<INT_PTR>(L"Open GLB/glTF (Ctrl+O)")},
            {STD_REDOW, kReloadId, 0, BTNS_BUTTON, {}, 0, reinterpret_cast<INT_PTR>(L"Reload from disk (F5)")},
            {0, 0, TBSTATE_ENABLED, BTNS_SEP, {}, 0, 0},
            {STD_FIND, kFitId, 0, BTNS_BUTTON, {}, 0, reinterpret_cast<INT_PTR>(L"Fit UV view (Ctrl+0)")},
            {STD_PRINTPRE, kPreviewId, 0, BTNS_BUTTON, {}, 0,
             reinterpret_cast<INT_PTR>(L"Show or refresh the 3D preview in the 3D pane (Ctrl+P)")},
        };
        SendMessageW(toolbar_, TB_ADDBUTTONSW, std::size(buttons), reinterpret_cast<LPARAM>(buttons));
        SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);

        status_ = child(0, STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP | SBT_TOOLTIPS, kStatusId);
        int parts[] = {-1};
        SendMessageW(status_, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(parts));

        ops_label_ = child(0, WC_STATICW, L"Registered &operations", SS_LEFT, kOpsLabelId);
        ops_list_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                          WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kOpsListId);
        jobs_label_ = child(0, WC_STATICW, L"&Jobs (no store open)", SS_LEFT, kJobsLabelId);
        jobs_list_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                           WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kJobsListId);
        // Each list, combo and edit follows its label, which names it for UI Automation and screen readers.
        details_label_ = child(0, WC_STATICW, L"&Details", SS_LEFT, kDetailsLabelId);
        details_ = child(WS_EX_CLIENTEDGE, WC_EDITW, L"",
                         WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                             ES_AUTOHSCROLL, kDetailsId);
        SendMessageW(details_, EM_SETLIMITTEXT, 65536, 0);
        for (const auto& descriptor : ops::registry()) {
            const auto text = widen(descriptor.name) + L" v" + std::to_wstring(descriptor.version);
            SendMessageW(ops_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
        material_label_ = child(0, WC_STATICW, L"&Material", SS_LEFT, kMaterialLabelId);
        material_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kMaterialId);
        camera_label_ = child(0, WC_STATICW, L"3D &camera (preset, by the camera's side of the model)", SS_LEFT, kCameraLabelId);
        camera_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kCameraId);
        for (const char* preset : kCookCameraPresets)
            if (std::string(preset) != "custom") SendMessageW(camera_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(preset).c_str()));
        SendMessageW(camera_combo_, CB_SETCURSEL, 0, 0);
        channel_label_ = child(0, WC_STATICW, L"UV background (&texture channel of the material)", SS_LEFT, kChannelLabelId);
        channel_combo_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kChannelId);
        face_label_ = child(0, WC_STATICW, L"Diagnostic &faces", SS_LEFT, kFaceLabelId);
        faces_ = child(WS_EX_CLIENTEDGE, WC_LISTBOXW, L"",
                       WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS, kFaceListId);
        uv_ = create_uv_view(hwnd_, kUvId);
        if (!uv_) throw std::runtime_error("Cannot create the UV view");
        const auto style = GetWindowLongPtrW(uv_, GWL_STYLE);
        if (!(style & WS_TABSTOP)) SetWindowLongPtrW(uv_, GWL_STYLE, style | WS_TABSTOP);
        // The docked 3D pane beside the UV view, with the splitter between them; both are tab stops and their window
        // text is their accessible name (the pane's text also tells the preview state).
        splitter_ = child(0, kSplitterClassName, L"Splitter between the UV view and the 3D preview", WS_TABSTOP, kSplitterId);
        pane_ = child(0, kPaneClassName, L"3D preview: not running", WS_TABSTOP | WS_CLIPCHILDREN, kPaneId);

        update_font();
        populate_materials();
        update_commands();
        update_status();
        layout(); // A window that is never shown (hidden test runs) receives no first WM_SIZE.
    }

    void update_font() {
        NONCLIENTMETRICSW metrics{sizeof(metrics)};
        if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_))
            throw std::runtime_error("Cannot read the system message font");
        const HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
        if (!font) throw std::runtime_error("Cannot create the interface font");
        for (const HWND window : {toolbar_, status_, material_label_, material_combo_, face_label_, faces_, uv_,
                                  ops_label_, ops_list_, jobs_label_, jobs_list_, details_, camera_label_, camera_combo_,
                                  channel_label_, channel_combo_, details_label_})
            if (window) SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_) DeleteObject(font_);
        font_ = font;
        if (const HDC dc = GetDC(hwnd_)) {
            const HGDIOBJ old = SelectObject(dc, font_);
            TEXTMETRICW text{};
            if (GetTextMetricsW(dc, &text)) text_height_ = text.tmHeight;
            SelectObject(dc, old);
            ReleaseDC(hwnd_, dc);
        }
    }

    void layout() {
        if (!toolbar_ || !status_) return;
        SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);
        SendMessageW(status_, WM_SIZE, 0, 0);
        RECT client{}, bar{}, status{};
        GetClientRect(hwnd_, &client);
        GetWindowRect(toolbar_, &bar);
        GetWindowRect(status_, &status);
        const int top = bar.bottom - bar.top, bottom = client.bottom - (status.bottom - status.top);
        const int margin = scale(8), label = text_height_ + scale(4);
        // Job column (operations, jobs, provenance) on the left; the asset columns keep their layout in the rest.
        const int jobs = std::clamp(static_cast<int>(client.right) * 26 / 100, scale(180), scale(360));
        const int height = std::max(bottom - top - 2 * margin - 4 * label, scale(60));
        int y = top + margin;
        MoveWindow(ops_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(ops_list_, margin, y, jobs, height * 22 / 100, TRUE);
        y += height * 22 / 100;
        MoveWindow(jobs_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(jobs_list_, margin, y, jobs, height * 28 / 100, TRUE);
        y += height * 28 / 100 + margin;
        MoveWindow(details_label_, margin, y, jobs, label, TRUE);
        y += label;
        MoveWindow(details_, margin, y, jobs, std::max(bottom - margin - y, scale(40)), TRUE);
        const int origin = margin + jobs, width = client.right - origin;
        const int left = std::max(scale(160), std::min(std::clamp(width * 34 / 100, scale(220), scale(440)),
                                                        width - scale(240)));
        y = top + margin;
        MoveWindow(material_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(material_combo_, origin + margin, y, left, scale(320), TRUE);
        RECT combo{};
        GetWindowRect(material_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(camera_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(camera_combo_, origin + margin, y, left, scale(240), TRUE);
        GetWindowRect(camera_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(channel_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(channel_combo_, origin + margin, y, left, scale(240), TRUE);
        GetWindowRect(channel_combo_, &combo);
        y += combo.bottom - combo.top + margin;
        MoveWindow(face_label_, origin + margin, y, left, label, TRUE);
        y += label;
        MoveWindow(faces_, origin + margin, y, left, std::max(bottom - margin - y, scale(40)), TRUE);
        const int x = origin + margin + left + margin;
        // The UV view and the docked 3D pane share the rest, split by the splitter; each keeps at least 32 px (DPI-
        // scaled) when there is room for both.
        const int rest = std::max(static_cast<int>(client.right) - x - margin, 1), tall = std::max(bottom - top - 2 * margin, 1);
        const int grip = scale(6), least = scale(32);
        split_shared_ = std::max(rest - grip, 2);
        int uv_width = split_shared_ / 2;
        if (split_shared_ >= 2 * least)
            uv_width = std::clamp(static_cast<int>(std::lround(split_shared_ * split_)), least, split_shared_ - least);
        MoveWindow(uv_, x, top + margin, uv_width, tall, TRUE);
        MoveWindow(splitter_, x + uv_width, top + margin, grip, tall, TRUE);
        MoveWindow(pane_, x + uv_width + grip, top + margin, split_shared_ - uv_width, tall, TRUE);
    }

    // The splitter puts the UV view's right edge at `uv_width` pixels (clamped by layout).
    void set_split(int uv_width) {
        if (split_shared_ <= 0) return;
        split_ = std::clamp(static_cast<double>(uv_width) / split_shared_, 0.0, 1.0);
        layout();
        RECT uv{};
        GetWindowRect(uv_, &uv);
        message_ = L"UV view " + std::to_wstring(uv.right - uv.left) + L" px, 3D pane " +
                   std::to_wstring(std::max(split_shared_ - static_cast<int>(uv.right - uv.left), 0)) + L" px wide";
        update_status();
    }

    int uv_width() const {
        RECT uv{};
        GetWindowRect(uv_, &uv);
        return uv.right - uv.left;
    }

    // Splitter: drag with the mouse (captured while the button is down) or move with the arrow keys (16 px, DPI-
    // scaled), Home (smallest UV view) and End (smallest 3D pane).
    LRESULT splitter_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(splitter_, nullptr, TRUE);
            return 0;
        case WM_LBUTTONDOWN:
            SetFocus(splitter_);
            SetCapture(splitter_);
            drag_origin_ = static_cast<short>(LOWORD(lparam));
            return 0;
        case WM_MOUSEMOVE:
            if (drag_origin_ >= 0 && (wparam & MK_LBUTTON)) set_split(uv_width() + static_cast<short>(LOWORD(lparam)) - drag_origin_);
            return 0;
        case WM_LBUTTONUP:
            if (drag_origin_ >= 0) {
                drag_origin_ = -1;
                ReleaseCapture();
            }
            return 0;
        case WM_CAPTURECHANGED:
            drag_origin_ = -1;
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_LEFT) set_split(uv_width() - scale(16));
            else if (wparam == VK_RIGHT) set_split(uv_width() + scale(16));
            else if (wparam == VK_HOME) set_split(0);
            else if (wparam == VK_END) set_split(split_shared_);
            else break;
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(splitter_, &paint);
            RECT area{};
            GetClientRect(splitter_, &area);
            FillRect(dc, &area, GetSysColorBrush(COLOR_BTNFACE));
            RECT line{area.right / 2, area.top, area.right / 2 + 1, area.bottom};
            FillRect(dc, &line, GetSysColorBrush(COLOR_BTNSHADOW));
            if (GetFocus() == splitter_) DrawFocusRect(dc, &area);
            EndPaint(splitter_, &paint);
            return 0;
        }
        default:
            break;
        }
        return DefWindowProcW(splitter_, message, wparam, lparam);
    }

    // The docked 3D pane: the preview child's window fills it while one runs; otherwise it shows its state. Focus
    // entering the pane goes on to the child's window; the child hands it back with focus_message_ on Tab.
    LRESULT pane_message(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == ready_message_ && ready_message_) {
            on_preview_ready(reinterpret_cast<HWND>(wparam), static_cast<DWORD>(lparam));
            return 0;
        }
        if (message == focus_message_ && focus_message_) {
            if (const HWND next = GetNextDlgTabItem(hwnd_, pane_, wparam != 0)) SetFocus(next);
            return 0;
        }
        switch (message) {
        case WM_GETDLGCODE: {
            const auto* key = reinterpret_cast<const MSG*>(lparam);
            return key && key->message == WM_KEYDOWN && key->wParam == VK_RETURN ? DLGC_WANTMESSAGE : 0;
        }
        case WM_SETFOCUS:
            if (preview_.view && IsWindow(preview_.view)) SetFocus(preview_.view);
            else InvalidateRect(pane_, nullptr, TRUE);
            return 0;
        case WM_KILLFOCUS:
            InvalidateRect(pane_, nullptr, TRUE);
            return 0;
        case WM_LBUTTONDOWN:
            SetFocus(pane_);
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_RETURN) {
                PostMessageW(hwnd_, WM_COMMAND, kPreviewId, 0);
                return 0;
            }
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(pane_, &paint);
            RECT area{};
            GetClientRect(pane_, &area);
            FillRect(dc, &area, GetSysColorBrush(COLOR_BTNFACE));
            DrawEdge(dc, &area, EDGE_SUNKEN, BF_RECT);
            if (!preview_.view) {
                wchar_t text[256]{};
                GetWindowTextW(pane_, text, static_cast<int>(std::size(text)));
                const std::wstring shown = std::wstring(text) + (document_ && !preview_.process ? L"\nPress Enter or Ctrl+P to show the loaded asset here." : L"");
                const HGDIOBJ old = SelectObject(dc, font_);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
                RECT box = area;
                InflateRect(&box, -scale(8), -scale(8));
                DrawTextW(dc, shown.c_str(), -1, &box, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
                SelectObject(dc, old);
                if (GetFocus() == pane_) DrawFocusRect(dc, &area);
            }
            EndPaint(pane_, &paint);
            return 0;
        }
        default:
            break;
        }
        return DefWindowProcW(pane_, message, wparam, lparam);
    }

    // Window procedure of the pane and the splitter: the workbench is their parent's GWLP_USERDATA.
    static LRESULT CALLBACK part_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(GetParent(window), GWLP_USERDATA));
        if (!self || (window != self->pane_ && window != self->splitter_)) return DefWindowProcW(window, message, wparam, lparam);
        try {
            return window == self->pane_ ? self->pane_message(message, wparam, lparam) : self->splitter_message(message, wparam, lparam);
        } catch (const std::exception& error) {
            self->report_error(widen(error.what()));
        } catch (...) {
            self->report_error(L"Unexpected internal error");
        }
        return 0;
    }

    void set_pane_text(const std::wstring& text) {
        if (!pane_) return;
        SetWindowTextW(pane_, text.c_str());
        InvalidateRect(pane_, nullptr, TRUE);
    }

    // The child's window announced itself: it must be the launched preview's own window, a child of the pane.
    void on_preview_ready(HWND view, DWORD pid) {
        DWORD owner{};
        if (!preview_.process || !preview_.capture.empty() || !view || pid != preview_.pid ||
            !GetWindowThreadProcessId(view, &owner) || owner != preview_.pid || GetParent(view) != pane_) {
            message_ = L"Error: a window that is not the launched 3D preview tried to join the 3D pane; ignored";
            update_status();
            return;
        }
        preview_.view = view;
        set_pane_text(L"3D preview: running (PID " + std::to_wstring(preview_.pid) + L")");
        if (GetFocus() == pane_) SetFocus(view);
        update_commands();
        update_status();
    }

    void enable(int id, bool on) {
        SendMessageW(toolbar_, TB_ENABLEBUTTON, id, MAKELPARAM(on ? TRUE : FALSE, 0));
        EnableMenuItem(menu_, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
    }

    void update_commands() override {
        if (!toolbar_ || !menu_) return;
        const bool loaded = document_ != nullptr;
        enable(kOpenId, !busy_ && !preview_.process);
        enable(kReloadId, !busy_ && !preview_.process && !path_.empty());
        enable(kFitId, loaded);
        // Ctrl+P while the docked preview runs refreshes it (close, cook again, reopen).
        enable(kPreviewId, !busy_ && loaded && (!preview_.process || preview_.view));
        EnableMenuItem(menu_, kClosePreviewId, MF_BYCOMMAND | (preview_.view ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu_, kCaptureId, MF_BYCOMMAND | (!busy_ && loaded && !preview_.process ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu_, kCompareId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        EnableMenuItem(menu_, kRendererId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        if (camera_combo_) EnableWindow(camera_combo_, !preview_.process);
        EnableMenuItem(menu_, kOpenStoreId, MF_BYCOMMAND | (busy_ ? MF_GRAYED : MF_ENABLED));
        const bool job = jobs_list_ && SendMessageW(jobs_list_, LB_GETCURSEL, 0, 0) != LB_ERR;
        EnableMenuItem(menu_, kOpenJobId, MF_BYCOMMAND | (!busy_ && !preview_.process && job ? MF_ENABLED : MF_GRAYED));
        EnableWindow(material_combo_, loaded);
        if (channel_combo_) EnableWindow(channel_combo_, loaded && !channels_.empty());
    }

    // Rebuilds the channel combo for the current material and restores the checker.
    void populate_channels() {
        if (!channel_combo_) return;
        SendMessageW(channel_combo_, CB_RESETCONTENT, 0, 0);
        if (uv_) uv_view_set_background(uv_, nullptr);
        list_channels();
        SendMessageW(channel_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Checker"));
        for (const auto& channel : channels_)
            SendMessageW(channel_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(channel_text(channel).c_str()));
        SendMessageW(channel_combo_, CB_SETCURSEL, 0, 0);
        EnableWindow(channel_combo_, document_ && !channels_.empty());
    }

    // An image that could not be decoded shows the reason in the status bar and keeps the checker.
    void on_channel_change() {
        const auto row = SendMessageW(channel_combo_, CB_GETCURSEL, 0, 0);
        if (uv_) uv_view_set_background(uv_, nullptr);
        if (!choose_channel(row == CB_ERR ? 0 : static_cast<std::size_t>(row))) SendMessageW(channel_combo_, CB_SETCURSEL, 0, 0);
        else if (uv_ && background_.width) uv_view_set_background(uv_, &background_);
        update_status();
    }

    void update_status() override {
        if (!status_) return;
        PreviewStatus preview;
        preview.selection = L" (linked to the 3D highlight)";
        preview.view = {L"camera " + camera_text(), L"3D shows " + widen(cook_channel())};
        if (preview_.process)
            preview.work.push_back((preview_.capture.empty() ? L"3D preview running (PID " : L"3D capture running (PID ") + std::to_wstring(preview_.pid) + L")");
        if (!last_capture_.empty()) preview.work.push_back(last_capture_);
        const auto text = status_text(preview);
        SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }

    std::optional<fs::path> choose_file(const wchar_t* filter, const wchar_t* title) {
        if (hidden_) return std::nullopt; // hidden test runs never open a dialog
        std::wstring buffer(32768, L'\0');
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = filter;
        dialog.lpstrFile = buffer.data();
        dialog.nMaxFile = static_cast<DWORD>(buffer.size());
        dialog.lpstrTitle = title;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER;
        if (!GetOpenFileNameW(&dialog)) {
            if (const DWORD error = CommDlgExtendedError())
                throw std::runtime_error("File dialog failed with code " + std::to_string(error));
            return std::nullopt;
        }
        buffer.resize(wcslen(buffer.c_str()));
        return fs::path(buffer);
    }

    bool choose_renderer() {
        const auto chosen = choose_file(L"UzEngine runtime (*.dll)\0*.dll\0", L"Choose trusted UzEngine runtime DLL");
        if (!chosen) return false;
        renderer_ = *chosen;
        message_ = L"Renderer for this session: " + renderer_.wstring();
        update_status();
        return true;
    }

    void on_command(int id, int code, HWND control) {
        if (control == material_combo_ && id == kMaterialId) {
            if (code == CBN_SELCHANGE) on_material_change();
            return;
        }
        if (control == camera_combo_ && id == kCameraId) {
            if (code == CBN_SELCHANGE) update_status();
            return;
        }
        if (control == channel_combo_ && id == kChannelId) {
            if (code == CBN_SELCHANGE) on_channel_change();
            return;
        }
        if (control == faces_ && id == kFaceListId) {
            if (code == LBN_SELCHANGE) on_face_selection();
            return;
        }
        if (control == jobs_list_ && id == kJobsListId) {
            if (code == LBN_SELCHANGE) show_selected_job();
            else if (code == LBN_DBLCLK) open_selected_job();
            return;
        }
        switch (id) {
        case kOpenId:
            if (!busy_)
                if (const auto path = choose_file(L"glTF assets (*.glb;*.gltf)\0*.glb;*.gltf\0", L"Open GLB/glTF"))
                    start_load(*path);
            break;
        case kReloadId:
            reload();
            break;
        case kOpenStoreId:
            if (!busy_)
                if (const auto folder = test_store_folder() ? test_store_folder() : choose_folder()) open_store(*folder);
            break;
        case kOpenJobId:
            open_selected_job();
            break;
        case kServiceId:
            if (!busy_) open_service();
            else {
                message_ = L"Busy: wait for the current job before opening a writable job service";
                update_status();
            }
            break;
        case kSubmitId:
            if (!busy_) submit_from_request();
            else {
                message_ = L"Busy: wait for the current job before submitting";
                update_status();
            }
            break;
        case kRepairFaceId:
            if (!busy_) guarded([&] { repair_selected_face(); });
            else {
                message_ = L"Busy: wait for the current job before repairing a face";
                update_status();
            }
            break;
        case kCancelSubmitId:
            cancel_submission();
            break;
        case kFitId:
            if (document_) uv_view_fit(uv_);
            break;
        case kPreviewId:
            start_preview(false);
            break;
        case kClosePreviewId:
            if (preview_.view && IsWindow(preview_.view)) {
                preview_.reopen = false;
                PostMessageW(preview_.view, WM_CLOSE, 0, 0);
                message_ = L"Closing the 3D preview";
                update_status();
            }
            break;
        case kCaptureId:
            start_preview(true);
            break;
        case kOrbitLeftId: orbit(-15, 0, 1); break;
        case kOrbitRightId: orbit(15, 0, 1); break;
        case kOrbitUpId: orbit(0, 15, 1); break;
        case kOrbitDownId: orbit(0, -15, 1); break;
        case kZoomInId: orbit(0, 0, 1 / 1.25); break;
        case kZoomOutId: orbit(0, 0, 1.25); break;
        case kCameraResetId:
            yaw_deg_ = pitch_deg_ = 0;
            distance_factor_ = 1.2;
            orbit(0, 0, 1);
            break;
        case kCompareId:
            if (!busy_) guarded([&] { compare_captures(); });
            else {
                message_ = L"Busy: wait for the current job before comparing captures";
                update_status();
            }
            break;
        case kRendererId:
            if (!busy_) choose_renderer();
            break;
        case kExitId:
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        default: // IDOK/IDCANCEL from dialog keyboard routing need no action.
            break;
        }
    }

    void show_details(const std::wstring& text) override { SetWindowTextW(details_, text.c_str()); }
    std::optional<std::size_t> selected_face() const override { return uv_ ? uv_view_selected_face(uv_) : std::nullopt; }
    bool preview_open() const override { return preview_.process != nullptr; }

    void show_document() override {
        uv_view_set_mesh(uv_, &document_->loaded.mesh, &document_->report);
        populate_materials();
        populate_channels();
        populate_faces();
        SetWindowTextW(hwnd_, (std::wstring(kTitle) + L" - " + document_->path.filename().wstring()).c_str());
    }

    void clear_document() override {
        if (uv_) uv_view_set_mesh(uv_, nullptr, nullptr); // Before the borrowed data goes away.
        document_.reset();
        material_.reset();
        populate_materials();
        populate_channels();
        populate_faces();
        SetWindowTextW(hwnd_, kTitle);
    }

    // Root and store folders come from UZASSET_TEST_SERVICE_ROOT/_STORE in tests, else two folder dialogs.
    void open_service() {
        std::optional<fs::path> root, store;
        if (const auto value = test_value(L"UZASSET_TEST_SERVICE_ROOT")) root = fs::path(*value);
        else root = choose_folder();
        if (!root) return;
        if (const auto value = test_value(L"UZASSET_TEST_SERVICE_STORE")) store = fs::path(*value);
        else store = choose_folder();
        if (!store) return;
        Model::open_service(*root, *store);
    }

    // The request (operation, named source paths, parameters) comes from UZASSET_TEST_SUBMIT in tests; parameters are
    // normalized by the registry before anything is hashed or submitted.
    void submit_from_request() {
        if (!service_) {
            message_ = L"Error: open a writable job service first";
            update_status();
            return;
        }
        const auto file = test_value(L"UZASSET_TEST_SUBMIT");
        if (!file) {
            show_submit_form();
            return;
        }
        try {
            std::ifstream in{fs::path(*file)};
            submit_spec(nlohmann::json::parse(in));
        } catch (const std::exception& failure) {
            message_ = L"Error: submission refused: " + widen(failure.what());
            update_status();
        }
    }

    // The form lists the registry's operations; choosing one fills the request with its source names and the
    // registry's parameter defaults, and the hint shows each parameter's kind, default and range.
    void show_submit_form() {
        if (form_) {
            if (!hidden_) SetForegroundWindow(form_);
            return;
        }
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW form_class{sizeof(form_class)};
        form_class.lpfnWndProc = &Workbench::form_procedure;
        form_class.hInstance = instance;
        form_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        form_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        form_class.lpszClassName = kSubmitClassName;
        if (!RegisterClassExW(&form_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot register the submission form class");
        form_ = CreateWindowExW(WS_EX_DLGMODALFRAME, kSubmitClassName, L"Submit Operation", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                CW_USEDEFAULT, CW_USEDEFAULT, scale(640), scale(520), hwnd_, nullptr, instance, this);
        if (!form_) throw std::runtime_error("Cannot create the submission form");
        const auto child = [&](const wchar_t* type, DWORD style, int id, int x, int y, int w, int h, const wchar_t* text = L"") {
            HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, scale(x), scale(y), scale(w), scale(h),
                                           form_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            return control;
        };
        // Each control follows its label, which names it for UI Automation and screen readers.
        child(WC_STATICW, SS_LEFT, kFormOperationLabelId, 10, 6, 610, 18, L"&Operation");
        form_operation_ = child(WC_COMBOBOXW, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, kFormOperationId, 10, 24, 610, 300);
        child(WC_STATICW, SS_LEFT, kFormRequestLabelId, 10, 58, 610, 18, L"&Request (JSON: sources and parameters)");
        form_request_ = child(WC_EDITW, WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
                              kFormRequestId, 10, 76, 610, 200);
        child(WC_STATICW, SS_LEFT, kFormHintLabelId, 10, 284, 610, 18, L"Parameter &hints");
        form_hint_ = child(WC_EDITW, WS_BORDER | ES_MULTILINE | ES_READONLY | WS_VSCROLL, kFormHintId, 10, 302, 610, 133);
        child(WC_BUTTONW, BS_DEFPUSHBUTTON | WS_TABSTOP, kFormSubmitId, 520, 445, 100, 28, L"Submit");
        for (const auto& descriptor : ops::registry())
            SendMessageW(form_operation_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(descriptor.name).c_str()));
        SendMessageW(form_operation_, CB_SETCURSEL, 0, 0);
        fill_form_template();
        if (!hidden_) ShowWindow(form_, SW_SHOWNORMAL);
    }

    std::string form_operation() const {
        const LRESULT index = SendMessageW(form_operation_, CB_GETCURSEL, 0, 0);
        const auto& operations = ops::registry();
        return index >= 0 && static_cast<std::size_t>(index) < operations.size() ? operations[static_cast<std::size_t>(index)].name
                                                                                : std::string();
    }

    void fill_form_template() {
        const ops::Descriptor* descriptor = ops::find(form_operation());
        if (!descriptor) return;
        const auto [text, hint] = submission_template(*descriptor);
        std::string crlf;
        for (const char c : text) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
        SetWindowTextW(form_request_, widen(crlf).c_str());
        SetWindowTextW(form_hint_, widen(hint).c_str());
    }

    void submit_form() {
        const int length = GetWindowTextLengthW(form_request_);
        std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
        GetWindowTextW(form_request_, text.data(), length + 1);
        text.resize(static_cast<std::size_t>(length));
        try {
            nlohmann::json spec = nlohmann::json::parse(narrow(text));
            spec["operation"] = form_operation();
            submit_spec(spec);
            DestroyWindow(form_);
        } catch (const std::exception& failure) {
            SetWindowTextW(form_hint_, (L"Refused: " + widen(failure.what())).c_str());
        }
    }

    static LRESULT CALLBACK form_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Workbench*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && message == WM_COMMAND) {
            if (LOWORD(wparam) == kFormOperationId && HIWORD(wparam) == CBN_SELCHANGE) self->fill_form_template();
            if (LOWORD(wparam) == kFormSubmitId) self->submit_form();
            return 0;
        }
        if (self && message == WM_DESTROY) {
            self->form_ = self->form_operation_ = self->form_request_ = self->form_hint_ = nullptr;
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    std::optional<fs::path> choose_folder() {
        if (hidden_) return std::nullopt; // hidden test runs never open a dialog
        IFileOpenDialog* dialog = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
            throw std::runtime_error("Cannot create the folder dialog");
        struct Release {
            IUnknown* item;
            ~Release() { if (item) item->Release(); }
        } release_dialog{dialog};
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(L"Open job store (the folder that holds jobs\\)");
        const HRESULT shown = dialog->Show(hwnd_);
        if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::nullopt;
        if (FAILED(shown)) throw std::runtime_error("Folder dialog failed");
        IShellItem* item = nullptr;
        if (FAILED(dialog->GetResult(&item))) throw std::runtime_error("Folder dialog returned no folder");
        Release release_item{item};
        PWSTR name = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) throw std::runtime_error("Folder has no file path");
        fs::path folder(name);
        CoTaskMemFree(name);
        return folder;
    }

    std::optional<std::size_t> selected_job_index() const override {
        const auto row = SendMessageW(jobs_list_, LB_GETCURSEL, 0, 0);
        if (row == LB_ERR) return std::nullopt;
        const auto data = SendMessageW(jobs_list_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
        if (data == LB_ERR || static_cast<std::size_t>(data) >= jobs_.size()) return std::nullopt;
        return static_cast<std::size_t>(data);
    }

    void select_job_row(const std::string& id) override {
        SendMessageW(jobs_list_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        for (std::size_t i = 0; i < jobs_.size(); ++i)
            if (jobs_[i].id == id) {
                const auto count = SendMessageW(jobs_list_, LB_GETCOUNT, 0, 0);
                for (LRESULT row = 0; row < count; ++row)
                    if (SendMessageW(jobs_list_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0) == static_cast<LRESULT>(i))
                        SendMessageW(jobs_list_, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
            }
    }

    void show_jobs() override {
        SendMessageW(jobs_list_, LB_RESETCONTENT, 0, 0);
        for (std::size_t i = 0; i < jobs_.size(); ++i) {
            const auto row = SendMessageW(jobs_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(job_row_text(jobs_[i]).c_str()));
            if (row < 0) throw std::runtime_error("Cannot fill the job list");
            SendMessageW(jobs_list_, LB_SETITEMDATA, static_cast<WPARAM>(row), static_cast<LPARAM>(i));
        }
        SetWindowTextW(jobs_label_, (L"&Jobs in " + store_.filename().wstring() + L" (" + std::to_wstring(jobs_.size()) +
                                     L")").c_str());
    }

    void populate_materials() {
        if (!material_combo_) return;
        SendMessageW(material_combo_, CB_RESETCONTENT, 0, 0);
        material_.reset();
        if (!document_) return;
        for (const auto& [text, id] : material_rows()) {
            const auto row = SendMessageW(material_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
            if (row < 0) throw std::runtime_error("Cannot fill the material list");
            SendMessageW(material_combo_, CB_SETITEMDATA, static_cast<WPARAM>(row), id ? static_cast<LPARAM>(*id) : kAllMaterials);
        }
        SendMessageW(material_combo_, CB_SETCURSEL, 0, 0);
        uv_view_set_material(uv_, std::nullopt);
    }

    void on_material_change() {
        const auto row = SendMessageW(material_combo_, CB_GETCURSEL, 0, 0);
        if (row < 0 || !document_) return;
        const auto data = SendMessageW(material_combo_, CB_GETITEMDATA, static_cast<WPARAM>(row), 0);
        material_ = data == kAllMaterials ? std::nullopt : std::optional<std::uint32_t>(static_cast<std::uint32_t>(data));
        uv_view_set_material(uv_, material_);
        populate_channels();
        populate_faces();
        update_status();
    }

    void populate_faces() {
        if (!faces_) return;
        SendMessageW(faces_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(faces_, LB_RESETCONTENT, 0, 0);
        rows_.clear();
        bool failed = false;
        shown_ = matching_ = 0;
        if (document_) {
            const auto indices = list_faces(kMaxRows);
            SendMessageW(faces_, LB_INITSTORAGE, indices.size(), 64);
            for (const auto index : indices) {
                const auto& face = document_->report.faces[index];
                const auto text = row_text(face);
                const auto row = SendMessageW(faces_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
                if (row < 0) { failed = true; break; }
                SendMessageW(faces_, LB_SETITEMDATA, static_cast<WPARAM>(row), static_cast<LPARAM>(face.triangle));
                rows_[face.triangle] = static_cast<int>(row);
                ++shown_;
            }
        }
        SendMessageW(faces_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(faces_, nullptr, TRUE);
        if (document_)
            if (const auto selected = uv_view_selected_face(uv_)) select_row(*selected);
        if (failed) message_ = L"Error: the face list ran out of space; showing a partial list";
    }

    void select_row(std::size_t triangle) {
        const auto row = rows_.find(triangle);
        SendMessageW(faces_, LB_SETCURSEL,
                     row == rows_.end() ? static_cast<WPARAM>(-1) : static_cast<WPARAM>(row->second), 0);
    }

    void on_face_selection() {
        const auto row = SendMessageW(faces_, LB_GETCURSEL, 0, 0);
        if (row == LB_ERR) {
            uv_view_select_face(uv_, std::nullopt);
        } else {
            const auto data = SendMessageW(faces_, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
            if (data != LB_ERR) uv_view_select_face(uv_, static_cast<std::size_t>(data));
        }
        update_status();
    }

    void on_uv_selection(std::size_t triangle) {
        if (triangle == SIZE_MAX) SendMessageW(faces_, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        else select_row(triangle);
        update_status();
    }

    // The hidden capture's destination: the test hook UZASSET_TEST_CAPTURE_OUTPUT, else a save dialog. The PNG and its
    // .json receipt must be new files in an existing folder (the preview child refuses to replace anything).
    std::optional<fs::path> choose_capture_output() {
        if (const auto value = test_value(L"UZASSET_TEST_CAPTURE_OUTPUT")) return fs::path(*value);
        if (hidden_) return std::nullopt;
        std::wstring buffer(32768, L'\0');
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = L"PNG capture (*.png)\0*.png\0";
        dialog.lpstrFile = buffer.data();
        dialog.nMaxFile = static_cast<DWORD>(buffer.size());
        dialog.lpstrTitle = L"Capture 3D preview to a new PNG (a .json receipt is written beside it)";
        dialog.lpstrDefExt = L"png";
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER | OFN_NOREADONLYRETURN;
        if (!GetSaveFileNameW(&dialog)) {
            if (const DWORD error = CommDlgExtendedError())
                throw std::runtime_error("File dialog failed with code " + std::to_string(error));
            return std::nullopt;
        }
        buffer.resize(wcslen(buffer.c_str()));
        return fs::path(buffer);
    }

    // Inputs from UZASSET_TEST_COMPARE ("first;second[;difference]")
    // in tests, else two open dialogs and a save dialog for the optional difference image.
    void compare_captures() {
        fs::path first, second, difference;
        if (const auto value = test_value(L"UZASSET_TEST_COMPARE")) {
            std::vector<std::wstring> parts;
            std::size_t start = 0;
            for (;;) {
                const auto at = value->find(L';', start);
                parts.push_back(value->substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
                if (at == std::wstring::npos) break;
                start = at + 1;
            }
            if (parts.size() < 2 || parts[0].empty() || parts[1].empty()) throw std::runtime_error("UZASSET_TEST_COMPARE needs first;second[;difference]");
            first = parts[0];
            second = parts[1];
            if (parts.size() > 2) difference = parts[2];
        } else {
            const auto a = choose_file(L"PNG capture (*.png)\0*.png\0", L"Compare: choose the capture");
            if (!a) return;
            const auto b = choose_file(L"PNG capture (*.png)\0*.png\0", L"Compare: choose the reference");
            if (!b) return;
            first = *a;
            second = *b;
        }
        Model::compare_captures(first, second, difference);
    }

    // The capture receipt (<png>.json) the hidden child published, read back once for the summary; never trusted
    // beyond its own hash fields (the PNG is rehashed here).
    std::wstring capture_summary(const fs::path& png) {
        fs::path receipt_path = png;
        receipt_path += L".json";
        std::error_code error;
        if (!fs::is_regular_file(receipt_path, error) || !fs::is_regular_file(png, error)) return L"capture receipt not published";
        if (fs::file_size(receipt_path, error) > kMaxReceiptBytes) return L"capture receipt too large to summarise";
        std::ifstream file(receipt_path, std::ios::binary);
        const auto receipt = nlohmann::json::parse(file, nullptr, false);
        if (receipt.is_discarded() || !receipt.is_object() || receipt.value("schema", "") != "uzasset-preview-capture-v1")
            return L"capture receipt is not uzasset-preview-capture-v1";
        const std::string png_hash = assembly::sha256_file(png);
        if (png_hash != receipt.value("png_sha256", "")) return L"INTEGRITY FAILURE: the published PNG does not match its receipt";
        std::string text = "Capture " + narrow(png.wstring()) + "\r\nPNG sha256 " + png_hash + "\r\nState: " + receipt.value("state", "") + "\r\n";
        text += "Renderer: " + receipt.value("renderer_path", "") + " sha256 " + receipt.value("renderer_sha256", "") + "\r\n";
        text += "Scene: " + receipt.value("source_path", "") + " sha256 " + receipt.value("source_sha256", "") + "\r\n";
        if (receipt.contains("camera") && receipt.at("camera").is_object()) {
            const auto& camera = receipt.at("camera");
            text += "Camera: " + text_of(camera.value("entity", nlohmann::json())) + " position " + text_of(camera.value("position", nlohmann::json())) +
                    " look_at " + text_of(camera.value("look_at", nlohmann::json())) + " fov " + text_of(camera.value("fov", nlohmann::json())) + "\r\n";
        }
        if (receipt.contains("runtime_camera") && receipt.at("runtime_camera").is_object())
            text += "Runtime camera: entity " + text_of(receipt.at("runtime_camera").value("entity_id", nlohmann::json())) + " fov " +
                    text_of(receipt.at("runtime_camera").value("fov", nlohmann::json())) + "\r\n";
        if (receipt.contains("cook_manifest") && receipt.at("cook_manifest").is_object()) {
            const auto& manifest = receipt.at("cook_manifest");
            text += "Cook manifest: sha256 " + manifest.value("sha256", "") + "\r\n";
            if (manifest.contains("camera") && manifest.at("camera").is_object()) {
                const auto& camera = manifest.at("camera");
                text += "Camera preset: " + text_of(camera.value("preset", nlohmann::json())) + " yaw " + text_of(camera.value("yaw_deg", nlohmann::json())) +
                        " pitch " + text_of(camera.value("pitch_deg", nlohmann::json())) + " distance factor " +
                        text_of(camera.value("distance_factor", nlohmann::json())) + "\r\n";
            }
            text += "3D channel: " + text_of(manifest.value("channel", nlohmann::json("none"))) + "; mapping " +
                    text_of(manifest.value("coordinate_mapping", nlohmann::json())) + "\r\n";
            if (manifest.contains("source_files"))
                for (const auto& source : manifest.at("source_files"))
                    text += "Source artifact: " + text_of(source.value("path", nlohmann::json())) + " sha256 " + text_of(source.value("sha256", nlohmann::json())) + "\r\n";
        }
        if (receipt.contains("selection") && receipt.at("selection").is_object())
            text += "Selected source faces: " + text_of(receipt.at("selection").value("source_faces", nlohmann::json())) + " (entity id " +
                    text_of(receipt.at("selection").value("entity_id", nlohmann::json())) + ")\r\n";
        if (receipt.contains("resources"))
            for (const auto& resource : receipt.at("resources"))
                text += "Resource: " + text_of(resource.value("asset", nlohmann::json())) + " " + text_of(resource.value("kind", nlohmann::json())) +
                        (resource.contains("sha256") ? " sha256 " + text_of(resource.at("sha256")) : std::string()) + "\r\n";
        if (receipt.contains("runtime_errors") && receipt.at("runtime_errors").is_array() && !receipt.at("runtime_errors").empty())
            text += "Runtime errors: " + std::to_string(receipt.at("runtime_errors").size()) + "\r\n";
        // What the view does not render, per artifact, and the rendering assumptions the receipt states.
        if (receipt.contains("cook_manifest") && receipt.at("cook_manifest").is_object()) {
            const auto notices = receipt.at("cook_manifest").value("notices", nlohmann::json::array());
            if (notices.is_array() && !notices.empty()) {
                text += "Material notices (not rendered by this view): " + std::to_string(notices.size()) + "\r\n";
                for (std::size_t i = 0; i < notices.size() && i < 20; ++i)
                    if (notices[i].is_object())
                        text += "  " + text_of(notices[i].value("artifact", nlohmann::json())) + ": " + text_of(notices[i].value("detail", nlohmann::json())) + "\r\n";
            }
        }
        if (receipt.contains("rendering_assumptions") && receipt.at("rendering_assumptions").is_object())
            for (const char* key : {"texture_colour_spaces", "texture_sampling", "faces", "lighting", "output"})
                text += std::string("Rendering (") + key + "): " + text_of(receipt.at("rendering_assumptions").value(key, nlohmann::json())) + "\r\n";
        SetWindowTextW(details_, widen(text).c_str());
        return L"Capture published: " + png.wstring() + L" (sha256 " + widen(png_hash.substr(0, 16)) + L"...)";
    }

    void start_preview(bool capture) {
        if (busy_ || !document_) return;
        if (preview_.process) {
            if (!capture && preview_.view && IsWindow(preview_.view)) {
                // Refresh: the docked preview closes and opens again with the current camera, selection and channel.
                preview_.reopen = true;
                PostMessageW(preview_.view, WM_CLOSE, 0, 0);
                message_ = L"Refreshing the 3D preview";
            } else {
                message_ = L"3D preview is already open; close it first (View > Close 3D Preview)";
            }
            update_status();
            return;
        }
        fs::path capture_output;
        if (capture) {
            const auto chosen = choose_capture_output();
            if (!chosen) return;
            capture_output = fs::absolute(*chosen);
            fs::path receipt = capture_output;
            receipt += L".json";
            std::error_code error;
            if (fs::exists(capture_output, error) || fs::exists(receipt, error)) {
                message_ = L"Error: capture destination already exists (never replaced): " + capture_output.wstring();
                update_status();
                return;
            }
            if (!fs::is_directory(capture_output.parent_path(), error)) {
                message_ = L"Error: capture folder does not exist: " + capture_output.parent_path().wstring();
                update_status();
                return;
            }
        }
        if (renderer_.empty()) {
            const int answer = hidden_ ? IDNO : MessageBoxW(hwnd_,
                L"No UzEngine runtime DLL is configured for the 3D preview.\n\n"
                L"Choose the trusted runtime DLL now? It is loaded only by the separate preview process.",
                L"3D Preview", MB_YESNO | MB_ICONINFORMATION);
            if (answer != IDYES || !choose_renderer()) {
                message_ = L"3D preview needs a runtime DLL: start with --renderer <absolute path> or use "
                           L"File > Choose Renderer DLL";
                update_status();
                return;
            }
        }
        std::error_code error;
        auto extension = renderer_.extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; });
        if (!renderer_.is_absolute() || extension != L".dll" || !fs::is_regular_file(renderer_, error)) {
            message_ = L"Error: renderer must be an existing absolute .dll path (" + renderer_.wstring() +
                       L"); use File > Choose Renderer DLL";
            update_status();
            return;
        }
        cook_folder_ = create_owned_folder();
        const auto source = document_->path, output = cook_folder_ / L"cook";
        // The cook carries the reference camera (preset, orbit, zoom), the UV view's selected face (the linked 3D
        // highlight) and what the 3D view shows: the source material, or the channel chosen as the UV background.
        CookOptions options;
        options.camera.preset = camera_preset();
        options.camera.yaw_deg = yaw_deg_;
        options.camera.pitch_deg = pitch_deg_;
        options.camera.distance_factor = distance_factor_;
        options.channel = cook_channel();
        if (const auto selected = uv_view_selected_face(uv_)) options.selected_faces.push_back(*selected);
        capture_output_ = capture_output;
        message_ = capture ? L"Cooking the 3D capture" : L"Cooking diagnostic 3D preview";
        try {
            begin_job(JobKind::cook, [source, output, options] {
                JobResult result;
                result.kind = JobKind::cook;
                try {
                    result.manifest = cook_preview(source, output, options);
                } catch (const std::exception& failure) {
                    result.error = failure.what();
                } catch (...) {
                    result.error = "Unknown cook failure";
                }
                return result;
            });
        } catch (...) {
            remove_owned(std::exchange(cook_folder_, {}));
            throw;
        }
    }

    void finish_cook(JobResult* done) override {
        const auto folder = std::exchange(cook_folder_, {});
        if (!done) return remove_owned(folder);
        auto& result = *done;
        try {
            if (!result.error.empty()) throw std::runtime_error("preview cook failed: " + result.error);
            if (!document_) throw std::runtime_error("no asset is loaded");
            const auto& files = result.manifest.at("source").at("files");
            const auto& sources = document_->loaded.source_files;
            bool same = files.size() == sources.size();
            for (std::size_t i = 0; same && i < sources.size(); ++i)
                same = files.at(i).at("sha256").get<std::string>() == sources[i].sha256;
            if (!same) throw std::runtime_error("source changed since it was loaded; reload (F5) before the preview");
            launch_preview(folder, folder / L"cook" / L"scene.uzscene", std::exchange(capture_output_, {}));
        } catch (...) {
            capture_output_.clear();
            remove_owned(folder);
            throw;
        }
        const std::wstring selection = result.manifest.contains("selection") && result.manifest.at("selection").is_object()
            ? L"; selected face highlighted" : L"";
        const std::string channel = result.manifest.contains("material_view") && result.manifest.at("material_view").is_object()
            ? result.manifest.at("material_view").value("channel", "none") : "none";
        const std::size_t notices = result.manifest.contains("material_view") && result.manifest.at("material_view").is_object()
            ? result.manifest.at("material_view").value("notices", nlohmann::json::array()).size() : 0;
        message_ = (preview_.capture.empty() ? L"3D preview opening in the 3D pane" : L"3D capture started (hidden)") + std::wstring(L": camera ") +
                   camera_text() + L", showing " + widen(channel) + selection +
                   (notices ? L"; " + std::to_wstring(notices) + L" material notices (not rendered)" : std::wstring()) +
                   L"; preview only (GLB-embedded textures on TEXCOORD_0), not production approval";
    }

    void launch_preview(const fs::path& folder, const fs::path& scene, const fs::path& capture) {
        const auto executable = executable_path();
        std::wstring command = quote(executable.wstring()) + L" preview " + quote(scene.wstring()) + L" --renderer " +
                               quote(renderer_.wstring());
        if (!capture.empty()) command += L" --capture " + quote(capture.wstring()) + L" --frames 120";
        // The docked preview's window becomes a child of the 3D pane (the child checks the pane, this process and
        // its DPI awareness before loading the runtime).
        else command += L" --embed-parent " + std::to_wstring(reinterpret_cast<std::uintptr_t>(pane_));

        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        Handle log(CreateFileW((folder / L"preview.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!log.value) throw std::runtime_error("Cannot create the preview log");

        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size))
            throw std::runtime_error("Cannot prepare the preview process attributes");
        struct AttributeGuard {
            LPPROC_THREAD_ATTRIBUTE_LIST list;
            ~AttributeGuard() { DeleteProcThreadAttributeList(list); }
        } attribute_guard{attributes};
        HANDLE inherited = log.value; // Only the log handle reaches the child.
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited, sizeof(inherited),
                                       nullptr, nullptr))
            throw std::runtime_error("Cannot restrict the preview process handles");

        Handle job(CreateJobObjectW(nullptr, nullptr));
        if (!job.value) throw std::runtime_error("Cannot create the preview job object");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            throw std::runtime_error("Cannot configure the preview job object");

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = log.value;
        startup.StartupInfo.hStdError = log.value;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                            folder.c_str(), &startup.StartupInfo, &info))
            throw std::runtime_error("Cannot start the preview process (error " + std::to_string(GetLastError()) + ")");
        Handle process(info.hProcess), thread(info.hThread);
        if (!AssignProcessToJobObject(job.value, process.value) || ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
            TerminateProcess(process.value, 1);
            WaitForSingleObject(process.value, 5000);
            throw std::runtime_error("Cannot place the preview process in its job object");
        }
        preview_.process = process.release();
        preview_.job = job.release();
        preview_.pid = info.dwProcessId;
        preview_.folder = folder;
        preview_.capture = capture;
        if (capture.empty()) set_pane_text(L"3D preview: starting (PID " + std::to_wstring(preview_.pid) + L")");
    }

    std::wstring preview_failure(const fs::path& log) const {
        std::ifstream file(log, std::ios::binary | std::ios::ate);
        const auto end = file.tellg();
        if (end < 0) return L"error output unreadable";
        const auto count = std::min<std::streamoff>(static_cast<std::streamoff>(end), 65536);
        file.seekg(-count, std::ios::end);
        std::string text(static_cast<std::size_t>(count), '\0');
        file.read(text.data(), static_cast<std::streamsize>(count));
        text.resize(static_cast<std::size_t>(file.gcount()));
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        const auto line = text.substr(text.find_last_of('\n') == std::string::npos ? 0 : text.find_last_of('\n') + 1);
        const auto parsed = nlohmann::json::parse(line, nullptr, false);
        if (!parsed.is_discarded() && parsed.contains("error") && parsed["error"].contains("message") &&
            parsed["error"]["message"].is_string())
            return widen(parsed["error"]["message"].get<std::string>());
        return line.empty() ? L"no error output" : widen(line.substr(0, 400));
    }

    void on_preview_exit() {
        DWORD code = 1;
        GetExitCodeProcess(preview_.process, &code);
        auto child = std::exchange(preview_, {});
        CloseHandle(child.process);
        CloseHandle(child.job);
        std::wstring failure;
        if (code != 0) {
            try {
                failure = preview_failure(child.folder / L"preview.log");
            } catch (...) {
                failure = L"error output unreadable";
            }
        }
        remove_owned(child.folder); // The child has exited, so the private folder is no longer in use.
        const bool captured = !child.capture.empty();
        if (!captured) {
            // The docked view went with the child; the keyboard focus it held returns to the pane.
            set_pane_text(code == 0 ? L"3D preview: closed" : L"3D preview: ended with exit code " + std::to_wstring(code));
            if (!GetFocus() && GetActiveWindow() == hwnd_) SetFocus(pane_);
        }
        if (code == 0 && captured) {
            try {
                last_capture_ = capture_summary(child.capture);
            } catch (const std::exception& error) {
                last_capture_ = L"capture receipt unreadable: " + widen(error.what());
            }
            message_ = last_capture_.starts_with(L"Capture published") ? last_capture_ : L"Error: " + last_capture_;
        } else if (code == 0) {
            message_ = L"3D preview closed";
        } else {
            message_ = (captured ? L"Error: 3D capture exited with code " : L"Error: 3D preview exited with code ") + std::to_wstring(code) + L": " + failure;
            if (captured) last_capture_.clear();
        }
        update_commands();
        update_status();
        if (code == 0 && child.reopen) start_preview(false);
    }

    // Waits for the preview child while answering only the messages other threads send to this one (a docked
    // child's window teardown can send to its parent), never the posted ones.
    bool wait_for_preview(DWORD milliseconds) {
        const ULONGLONG deadline = GetTickCount64() + milliseconds;
        for (;;) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            const DWORD wait = MsgWaitForMultipleObjectsEx(1, &preview_.process, static_cast<DWORD>(deadline - now), QS_SENDMESSAGE, 0);
            if (wait == WAIT_OBJECT_0) return true;
            if (wait != WAIT_OBJECT_0 + 1) return false;
            MSG message;
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
    }

    // Stop the owned preview first; never leave close blocked on non-cancellable import.
    void shutdown() noexcept {
        if (shut_down_) return;
        shut_down_ = true;
        stop_jobs();
        if (preview_.process) {
            // A docked preview is asked to close first (it shuts its runtime down and exits 0); only one that does not
            // end within 3 s is ended by closing its kill-on-close job, like a capture child.
            if (preview_.view && IsWindow(preview_.view) && PostMessageW(preview_.view, WM_CLOSE, 0, 0)) wait_for_preview(3000);
            CloseHandle(preview_.job);
            const bool exited = WaitForSingleObject(preview_.process, 5000) == WAIT_OBJECT_0;
            CloseHandle(preview_.process);
            if (exited) remove_owned(preview_.folder);
            preview_ = {};
        }
        if (busy_ && status_) {
            SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(L"Closing: waiting for the background job"));
            UpdateWindow(status_);
        }
        if (!wait_for_jobs(std::chrono::seconds(3))) {
            // Import owns no source writes. Preserve any unfinished private cook directory.
            OutputDebugStringW(L"UzAsset3D: forced-close-abandoned-worker (exit 1460)\n");
            TerminateProcess(GetCurrentProcess(), ERROR_TIMEOUT);
            std::abort();
        }
        if (form_) DestroyWindow(form_);
        close_service();
        remove_owned(std::exchange(cook_folder_, {}));
    }
};

} // namespace

int run_workbench(const WorkbenchOptions& options) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // Fails harmlessly if already set.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct ComGuard {
        bool active;
        ~ComGuard() { if (active) CoUninitialize(); }
    } com_guard{SUCCEEDED(com)};
    reclaim_orphaned_preview_folders();
    Workbench workbench(options);
    return workbench.run();
}

} // namespace uzasset
