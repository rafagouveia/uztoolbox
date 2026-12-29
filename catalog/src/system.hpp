// What the program asks of the system beside drawing: time, waiting, other programs. On Windows that is windows.h; elsewhere
// the same few names stand for the same things, so that nothing else has to know where it runs.
#pragma once
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#else
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

struct SDL_Window;
using HWND = SDL_Window*;
using HANDLE = int;   // a file descriptor: an event, a program that runs and a watched folder are all waited for with poll()
using BOOL = int;
using DWORD = std::uint32_t;
using DWORD64 = std::uint64_t;
using HRESULT = long;   // of the card
using LONG = std::int32_t;
struct RECT { LONG left, top, right, bottom; };
using LONGLONG = std::int64_t;
using ULONGLONG = std::uint64_t;
#define _Printf_format_string_
constexpr BOOL FALSE = 0, TRUE = 1;
constexpr DWORD INFINITE = ~0u, WAIT_OBJECT_0 = 0, WAIT_TIMEOUT = 258, WAIT_FAILED = ~0u;

ULONGLONG GetTickCount64();
void Sleep(DWORD milliseconds);
DWORD GetCurrentProcessId();
HANDLE CreateEventW(void*, BOOL by_hand, BOOL set, const wchar_t*);   // stays set until ResetEvent, whatever by_hand says
void SetEvent(HANDLE event);
void ResetEvent(HANDLE event);
void CloseHandle(HANDLE handle);
DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds);
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL all, DWORD milliseconds);   // for any of them: all is not asked for here
void SetWindowTextW(HWND window, const wchar_t* text);   // these three in window_linux.cpp
BOOL IsWindowVisible(HWND window);
void FlashWindow(HWND window, BOOL);
constexpr std::size_t _TRUNCATE = ~std::size_t{0};
template <std::size_t N> void strncpy_s(char (&to)[N], const char* from, std::size_t) { std::snprintf(to, N, "%s", from); }
inline BOOL EqualRect(const RECT* a, const RECT* b) { return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom; }
inline int localtime_s(std::tm* out, const std::time_t* time) { return localtime_r(time, out) ? 0 : 1; }
#endif

namespace catalog {

#ifdef _WIN32
inline constexpr const wchar_t *kPython = L"python", *kMeshPython = L"Tools/mesh-venv/Scripts/python.exe";
#else
inline constexpr const wchar_t *kPython = L"python3", *kMeshPython = L"Tools/mesh-venv/bin/python";
#endif

std::filesystem::path own_path();        // of this program
bool process_runs(unsigned long pid);
double process_seconds();                 // of the processor, that this program has used
double process_age();                     // seconds since it was made
void open_text(const std::filesystem::path& file);   // in an editor, beside this program
void open_file(const std::filesystem::path& file);   // with the program for its kind
void show_in_folder(const std::filesystem::path& file);
#ifndef _WIN32
std::string address_of(const std::filesystem::path& file);   // file://..., as programs hand files to each other
#endif
struct Fonts { std::filesystem::path plain, strong; };
Fonts system_fonts();                    // of the interface; empty: what is not there

}  // namespace catalog
