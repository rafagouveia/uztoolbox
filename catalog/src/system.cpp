#include "system.hpp"

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#include <shellapi.h>
#else
#include <fontconfig/fontconfig.h>

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

ULONGLONG GetTickCount64() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<ULONGLONG>(now.tv_sec) * 1000 + static_cast<ULONGLONG>(now.tv_nsec) / 1000000;
}
void Sleep(DWORD milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }
DWORD GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }
HANDLE CreateEventW(void*, BOOL, BOOL set, const wchar_t*) { return eventfd(set ? 1 : 0, EFD_NONBLOCK | EFD_CLOEXEC); }
void SetEvent(HANDLE event) { eventfd_write(event, 1); }
void ResetEvent(HANDLE event) { eventfd_t count; eventfd_read(event, &count); }
void CloseHandle(HANDLE handle) { if (handle >= 0) close(handle); }
DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds) { return WaitForMultipleObjects(1, &handle, FALSE, milliseconds); }
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL, DWORD milliseconds) {
    pollfd all[64];   // as many as Windows waits for; and what has fallen waits here too, without asking for memory
    count = std::min<DWORD>(count, 64);
    for (DWORD i = 0; i < count; ++i) all[i] = {handles[i], POLLIN, 0};
    const auto end = GetTickCount64() + milliseconds;
    for (;;) {
        const auto now = GetTickCount64();
        const int left = milliseconds == INFINITE ? -1 : static_cast<int>(std::min<ULONGLONG>(end > now ? end - now : 0, 0x7fffffff));
        const int found = ::poll(all, count, left);
        if (found < 0 && errno != EINTR) return WAIT_FAILED;
        if (found == 0) return WAIT_TIMEOUT;
        for (DWORD i = 0; found > 0 && i < count; ++i) if (all[i].revents) return WAIT_OBJECT_0 + i;
    }
}
#endif

namespace catalog {

std::filesystem::path own_path() {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
#else
    std::error_code none;
    return std::filesystem::read_symlink("/proc/self/exe", none);
#endif
}

bool process_runs(unsigned long pid) {
#ifdef _WIN32
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
#else
    return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;   // EPERM: it runs, for somebody else
#endif
}

#ifdef _WIN32
double process_seconds() {
    FILETIME made, ended, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user);
    const auto value = [](const FILETIME& t) { return (static_cast<double>(t.dwHighDateTime) * 4294967296. + t.dwLowDateTime) / 1e7; };
    return value(kernel) + value(user);
}

double process_age() {
    FILETIME made, ended, kernel, user, now;
    GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user);
    GetSystemTimePreciseAsFileTime(&now);
    const auto value = [](const FILETIME& t) { return static_cast<double>(std::uint64_t{t.dwHighDateTime} << 32 | t.dwLowDateTime) / 1e7; };
    return value(now) - value(made);
}
#else
double process_seconds() {
    timespec t{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

double process_age() {
    std::ifstream in("/proc/self/stat");
    std::string all((std::istreambuf_iterator<char>(in)), {});
    std::istringstream rest(all.substr(std::min(all.size(), all.rfind(')') + 1)));   // the name before it may hold anything
    std::string field;
    for (int i = 3; i <= 22; ++i) rest >> field;
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9 - std::strtod(field.c_str(), nullptr) / static_cast<double>(sysconf(_SC_CLK_TCK));
}
#endif

void open_text(const std::filesystem::path& file) {
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + file.wstring() + L"\"").c_str(), nullptr, SW_SHOW);
#else
    open_file(file);
#endif
}

#ifdef _WIN32
void open_file(const std::filesystem::path& file) { ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void show_in_folder(const std::filesystem::path& file) { ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + file.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL); }
#else
namespace {
bool run(std::vector<std::string> words) {
    std::vector<char*> list;
    for (auto& w : words) list.push_back(w.data());
    list.push_back(nullptr);
    pid_t pid;
    int state = 0;
    return !posix_spawnp(&pid, list[0], nullptr, nullptr, list.data(), environ) && waitpid(pid, &state, 0) == pid && WIFEXITED(state) && !WEXITSTATUS(state);
}
}  // namespace

std::string address_of(const std::filesystem::path& file) {
    std::string out = "file://";
    for (const char c : std::filesystem::absolute(file).string()) {
        char three[4];
        std::snprintf(three, sizeof three, "%%%02X", static_cast<unsigned char>(c));
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || std::strchr("/-._~", c);
        out += plain ? std::string(1, c) : three;
    }
    return out;
}

// In threads of their own: the program that finds the right one ends at once, but not always.
void open_file(const std::filesystem::path& file) { std::thread([name = file.string()] { run({"xdg-open", name}); }).detach(); }
void show_in_folder(const std::filesystem::path& file) {
    std::thread([address = address_of(file), folder = file.parent_path().string()] {   // a desktop whose file manager cannot point at a file opens the folder
        if (!run({"dbus-send", "--session", "--print-reply=literal", "--dest=org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1.ShowItems", "array:string:" + address, "string:"})) run({"xdg-open", folder});
    }).detach();
}
#endif

Fonts system_fonts() {
    Fonts out;
#ifdef _WIN32
    std::error_code none;
    if (std::filesystem::exists("C:/Windows/Fonts/segoeui.ttf", none)) out.plain = "C:/Windows/Fonts/segoeui.ttf";
    if (std::filesystem::exists("C:/Windows/Fonts/seguisb.ttf", none)) out.strong = "C:/Windows/Fonts/seguisb.ttf";
#else
    const auto find = [](int weight) {   // what this desktop writes its own menus with, or comes nearest to it
        std::filesystem::path file;
        FcPattern* wanted = FcPatternCreate();
        FcPatternAddString(wanted, FC_FAMILY, reinterpret_cast<const FcChar8*>("Segoe UI"));
        FcPatternAddString(wanted, FC_FAMILY, reinterpret_cast<const FcChar8*>("Noto Sans"));
        FcPatternAddString(wanted, FC_FAMILY, reinterpret_cast<const FcChar8*>("sans-serif"));
        FcPatternAddInteger(wanted, FC_WEIGHT, weight);
        FcPatternAddBool(wanted, FC_VARIABLE, FcFalse);
        FcConfigSubstitute(nullptr, wanted, FcMatchPattern);
        FcDefaultSubstitute(wanted);
        FcResult result;
        if (FcPattern* found = FcFontMatch(nullptr, wanted, &result)) {
            FcChar8* name = nullptr;
            if (FcPatternGetString(found, FC_FILE, 0, &name) == FcResultMatch) file = reinterpret_cast<const char*>(name);
            FcPatternDestroy(found);
        }
        FcPatternDestroy(wanted);
        const auto kind = file.extension();
        return kind == ".ttf" || kind == ".otf" ? file : std::filesystem::path();
    };
    out.plain = find(FC_WEIGHT_REGULAR);
    out.strong = find(FC_WEIGHT_DEMIBOLD);
#endif
    return out;
}

}  // namespace catalog
