#include "fall.hpp"

#include "rhi/rhi.hpp"
#include "version.h"

#ifdef _WIN32
#include <dbghelp.h>
#include <dxgi.h>
#include <psapi.h>
#include <shellapi.h>
#else
#include <SDL3/SDL.h>

#include <cxxabi.h>
#include <dlfcn.h>
#include <elf.h>
#include <execinfo.h>
#include <fcntl.h>
#include <link.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#include <chrono>
#endif

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace catalog::fall {
namespace {

namespace fs = std::filesystem;

constexpr int kNotes = 50, kFrames = 60, kKept = 10, kThreads = 32;
constexpr std::size_t kPath = 1024;
constexpr DWORD kPatience = 20000;      // milliseconds: then what fell ends without the rest of its log
constexpr const char *kUnread = "  not read yet", *kLast = "\nLast exception that was thrown in this thread, ";

struct Note { ULONGLONG at; DWORD thread; char text[200]; };

// What the log says of the time before the fall. That of a window lies in a file (crash/window.run), so that it outlives a fall in which nothing could be written any more.
struct Black {
    DWORD process;
    ULONGLONG started;
    std::atomic<unsigned> notes;
    Note note[kNotes];
    char model[300], tab[32], more[700];
    std::atomic<std::uint64_t> card_used;
};
Black in_memory;
Black* black = &in_memory;

struct Thrown { int count; void* frame[kFrames]; char words[400]; ULONGLONG at; };   // the last throw of a thread: caught or not, only here one knows where it came from
thread_local Thrown thrown;

struct Asked {
    const char* what = "";
    char words[600] = {};
#ifdef _WIN32
    EXCEPTION_POINTERS* pointers = nullptr;
#else
    void* frame[kFrames];
    int count = 0, signal = 0;
    const void* address = nullptr;
    bool written = false;
#endif
    const Thrown* thrown = nullptr;
    bool from_throw = false;   // the stack is that of the throw
    DWORD thread = 0;
    bool goes_on = false;
    const char* kind = "";     // of what goes on: part of the name of the log
};
Asked asked;
std::atomic<bool> busy{false}, falling{false};
HANDLE ask{}, ready{};
#ifdef _WIN32
HANDLE dumped{};
#endif
DWORD witness = 0;
fs::path::value_type folder[kPath], self[kPath], root_of[kPath];
char run_name[32];
bool is_window = false;
[[maybe_unused]] const wchar_t* through = nullptr;   // the backend it draws with, for the window that is opened again
std::atomic<uz::IRHIDevice*> device{nullptr};

struct Named { std::atomic<DWORD> id; const char* name; };
Named threads[kThreads];
std::atomic<int> thread_count{0};

const char* name_of(DWORD thread) {
    for (int i = std::min<int>(thread_count, kThreads) - 1; i >= 0; --i) if (threads[i].id == thread) return threads[i].name;
    return "of a library";
}

// ---- writing without memory of its own

void put(HANDLE file, const char* text, std::size_t size);
struct Out {
    HANDLE file;
    void operator()(_Printf_format_string_ const char* format, ...) const {
        char line[1600];
        va_list v;
        va_start(v, format);
        const int n = std::vsnprintf(line, sizeof line, format, v);
        va_end(v);
        if (n > 0) put(file, line, std::min<std::size_t>(n, sizeof line - 1));
    }
};
void write_log(HANDLE file, ULONGLONG at);
#ifdef _WIN32
constexpr DWORD kThrown = 0xE06D7363;   // the exception that a C++ throw is

ULONGLONG now() {
    FILETIME t;
    GetSystemTimePreciseAsFileTime(&t);
    return ULONGLONG{t.dwHighDateTime} << 32 | t.dwLowDateTime;
}

void put(HANDLE file, const char* text, std::size_t size) {
    DWORD done = 0;
    WriteFile(file, text, static_cast<DWORD>(size), &done, nullptr);
}

int walk(CONTEXT c, DWORD64* out) {   // of a thread that waits
    int n = 0;
    __try {
        while (n < kFrames && c.Rip) {
            out[n++] = c.Rip;
            DWORD64 base = 0, frame = 0;
            void* data = nullptr;
            if (const auto entry = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, entry, &c, &data, &frame, nullptr);
            else {   // it keeps nothing, or it was a jump to where no function is
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

const IMAGE_NT_HEADERS* header(HMODULE module) {
    const auto base = reinterpret_cast<const std::uint8_t*>(module);
    return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}

GUID symbols_of_this() {   // the mark the linker gave this program and its .pdb
    const auto base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto& at = header(GetModuleHandleW(nullptr))->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    const auto* d = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + at.VirtualAddress);
    for (DWORD i = 0; at.VirtualAddress && i < at.Size / sizeof *d; ++i)
        if (d[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW && !std::memcmp(base + d[i].AddressOfRawData, "RSDS", 4)) {
            GUID g;
            std::memcpy(&g, base + d[i].AddressOfRawData + 4, sizeof g);
            return g;
        }
    return {};
}

void put_guid(const Out& out, const GUID& g) {
    out("%08lx-%04x-%04x-", g.Data1, g.Data2, g.Data3);
    for (const auto b : g.Data4) out("%02x", b);
}

SYSTEMTIME utc_of(ULONGLONG at) {
    const FILETIME f{static_cast<DWORD>(at), static_cast<DWORD>(at >> 32)};
    SYSTEMTIME utc{};
    FileTimeToSystemTime(&f, &utc);
    return utc;
}
SYSTEMTIME local(ULONGLONG at) {
    const auto utc = utc_of(at);
    SYSTEMTIME here_{};
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &here_);
    return here_;
}

const char* meaning(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "memory that is not there (access violation)";
    case EXCEPTION_STACK_OVERFLOW: return "the stack is full";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "an instruction that does not exist";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a division by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "a page that could not be read from the disk";
    case EXCEPTION_BREAKPOINT: return "a breakpoint";
    case kThrown: return "an exception that nobody caught";
    default: return "a fault of the processor or of Windows";
    }
}

constexpr HRESULT kLost = DXGI_ERROR_DEVICE_REMOVED;
bool is_lost(HRESULT hr) { return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR; }
bool is_full(HRESULT hr) { return hr == E_OUTOFMEMORY; }
const char* reason_of(HRESULT why) {
    switch (why) {
    case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG: it took too long over what this program sent";
    case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED: it was taken away, or its driver was renewed";
    case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET: a wrong command stopped it";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR: the driver fell";
    case E_OUTOFMEMORY: return "E_OUTOFMEMORY: it has no room";
    case S_OK: return "the card says that nothing is wrong with it";
    default: return "a reason that this program does not know";
    }
}

SYSTEMTIME built_at() { return local((ULONGLONG{header(GetModuleHandleW(nullptr))->FileHeader.TimeDateStamp} + 11644473600ull) * 10000000ull); }

void write_fault(const Out& out, const Asked& a) {
    if (!a.pointers || a.from_throw) return;
    const auto& r = *a.pointers->ExceptionRecord;
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r.ExceptionCode == EXCEPTION_IN_PAGE_ERROR)
        out(", %s at %016llx", r.ExceptionInformation[0] == 0 ? "it was read" : r.ExceptionInformation[0] == 1 ? "it was written" : "it was to be run", static_cast<unsigned long long>(r.ExceptionInformation[1]));
    if (r.ExceptionCode) out(", code %08lx", r.ExceptionCode);
}

void write_memory(const Out& out) {
    MEMORYSTATUSEX m{sizeof m};
    GlobalMemoryStatusEx(&m);
    PROCESS_MEMORY_COUNTERS_EX p{sizeof p};
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&p), sizeof p);
    const double gb = 1024. * 1024 * 1024;
    out("Program:  %.2f GB of memory, %.2f GB of the video card\n", p.PrivateUsage / gb, black->card_used / gb);
    out("Machine:  %.1f of %.1f GB of memory free; Windows can promise %.1f GB more\n", m.ullAvailPhys / gb, m.ullTotalPhys / gb, m.ullAvailPageFile / gb);
}
void write_mark(const Out& out) { put_guid(out, symbols_of_this()); }

int frames_of(const Asked& a, DWORD64* frame) { return a.pointers ? walk(*a.pointers->ContextRecord, frame) : 0; }
const char* module_of(DWORD64 frame, DWORD64& base) {
    static wchar_t file_name[MAX_PATH * 2];
    static char narrow[MAX_PATH * 4];
    void* at = nullptr;
    RtlPcToFileHeader(reinterpret_cast<void*>(frame), &at);
    narrow[0] = 0;
    if (at) {
        GetModuleFileNameW(static_cast<HMODULE>(at), file_name, static_cast<DWORD>(std::size(file_name)));
        WideCharToMultiByte(CP_UTF8, 0, file_name, -1, narrow, sizeof narrow, nullptr, nullptr);
    }
    base = reinterpret_cast<DWORD64>(at);
    return narrow;
}

#else
#include "fall_linux.inl"
#endif

void write_before(const Out& out, const Black& b, ULONGLONG until) {
    out("\nWhat it did last, the newest at the end\n");
    const unsigned count = b.notes, first = count > kNotes ? count - kNotes : 0;
    for (unsigned i = first; i < count; ++i) {
        const auto& n = b.note[i % kNotes];
        if (!n.at) continue;
        const auto t = local(n.at);
        out("  %02u:%02u:%02u.%03u  %6.1f s before  %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, until > n.at ? (until - n.at) / 1e7 : 0., n.text);
    }
}

void head(const Out& out, const char* how, ULONGLONG at) {
    const auto t = local(at);
    const auto utc = utc_of(at);
    out("UzCatalog %s on %04u-%02u-%02u at %02u:%02u:%02u (%02u:%02u:%02u UTC)\n\n", how, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, utc.wHour, utc.wMinute, utc.wSecond);
}

void write_open(const Out& out, const Black& b) {
    out("Open:     %s, tab %s%s%s\n", b.model[0] ? b.model : "nothing", b.tab[0] ? b.tab : "none", b.more[0] ? "; " : "", b.more);
}

void write_log(HANDLE file, ULONGLONG at) {
    const Out out{file};
    const auto& a = asked;
    head(out, a.goes_on ? "went on after a fault" : "fell", at);
    out("What:     %s", a.what);
    write_fault(out, a);
    out("\n");
    if (a.words[0]) out("Words:    %s\n", a.words);
    out("Where:    %s\n", kUnread + 2);
    out("Thread:   %lu, %s\n", static_cast<unsigned long>(a.thread), name_of(a.thread));
    const auto built = built_at();
    out("Version:  Toolbox %s, built %04u-%02u-%02u %02u:%02u\n", CATALOG_VERSION, built.wYear, built.wMonth, built.wDay, built.wHour, built.wMinute);
    const auto ran = (at - black->started) / 10000000;
    out("Running:  %llu h %02llu min %02llu s, as %s\n", ran / 3600, ran / 60 % 60, ran % 60, run_name);
    write_open(out, *black);
    write_memory(out);
    out("Symbols:  ");
    write_mark(out);
    out("\n\nCall stack\n%s\n", kUnread);
    if (a.thrown && a.thrown->at && !a.from_throw) out("%s%.1f s before: %s\n", kLast, (at - a.thrown->at) / 1e7, a.thrown->words);
    write_before(out, *black, at);

    out("\nAddresses\n");
    static DWORD64 frame[kFrames];
    int count = 0;
    if (a.from_throw) for (int i = 0; i < a.thrown->count; ++i) frame[count++] = reinterpret_cast<DWORD64>(a.thrown->frame[i]);
    else count = frames_of(a, frame);
    for (int i = 0; i < count; ++i) {
        DWORD64 base = 0;
        const char* module = module_of(frame[i], base);
        out("  %016llx +%llx %s\n", static_cast<unsigned long long>(frame[i]), static_cast<unsigned long long>(base ? frame[i] - base : 0), module);
    }
}

#ifdef _WIN32
void serve() {   // the witness: a fall or a fault was told
    static wchar_t path[MAX_PATH * 3], line[MAX_PATH * 12], model[600], tab[64];
    const auto at = now();
    const auto t = local(at);
    CreateDirectoryW(folder, nullptr);
    swprintf_s(path, L"%s\\%04u-%02u-%02u-%02u%02u%02u-%hs-%lu.txt", folder, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, asked.goes_on ? asked.kind : run_name, GetCurrentProcessId());
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    write_log(file, at);
    FlushFileBuffers(file);
    CloseHandle(file);
    if (!asked.goes_on) black->process = 0;   // it is told: nothing is left for after_a_hard_end()
    MultiByteToWideChar(CP_UTF8, 0, black->model, -1, model, static_cast<int>(std::size(model)));
    MultiByteToWideChar(CP_UTF8, 0, black->tab, -1, tab, static_cast<int>(std::size(tab)));
    int n = swprintf_s(line, L"\"%s\" --root \"%s\" --fell \"%s\"", self, root_of, path);
    if (!asked.goes_on) n += swprintf_s(line + n, std::size(line) - n, L" --process %lu --thread %lu --pointers %llu", GetCurrentProcessId(), asked.thread, static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(asked.pointers)));
    if (!asked.goes_on && is_window) n += swprintf_s(line + n, std::size(line) - n, L" --again");
    if (!asked.goes_on && is_window && model[0]) n += swprintf_s(line + n, std::size(line) - n, L" --model \"%s\"", model);
    if (!asked.goes_on && is_window && tab[0]) n += swprintf_s(line + n, std::size(line) - n, L" --tab %s", tab);
    if (!asked.goes_on && is_window && through) n += swprintf_s(line + n, std::size(line) - n, L" --backend %s", through);
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION made{};
    if (!CreateProcessW(self, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, root_of, &startup, &made)) return;
    if (!asked.goes_on) {
        AllowSetForegroundWindow(made.dwProcessId);
        const HANDLE either[] = {dumped, made.hProcess};
        WaitForMultipleObjects(2, either, FALSE, kPatience - 5000);
    }
    CloseHandle(made.hThread);
    CloseHandle(made.hProcess);
}

#endif

bool give(const Asked& a) {   // to the witness, and waits until it has done with it
    if (!witness || GetCurrentThreadId() == witness) return false;
    if (!a.goes_on && falling.exchange(true)) {   // another thread fell first
        Sleep(kPatience);
        return false;
    }
    for (int i = 0; busy.exchange(true); ++i) {
        if (a.goes_on || i > 500) return false;
        Sleep(10);
    }
    asked = a;
    ResetEvent(ready);
    SetEvent(ask);
    const bool done = WaitForSingleObject(ready, kPatience) == WAIT_OBJECT_0;
    if (done && a.goes_on) busy = false;
    return done;
}

#ifdef _WIN32
void end(DWORD code) { TerminateProcess(GetCurrentProcess(), code); }   // without Windows' own report: ours is written

LONG WINAPI unhandled(EXCEPTION_POINTERS* p) {
    static Asked a;   // the stack may be full
    if (!falling) {
        a.what = meaning(p->ExceptionRecord->ExceptionCode);
        a.words[0] = 0;
        if (p->ExceptionRecord->ExceptionCode == kThrown) strncpy_s(a.words, thrown.words, _TRUNCATE);
        a.pointers = p;
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    if (!give(a)) return EXCEPTION_CONTINUE_SEARCH;   // then Windows keeps its dump
    end(p->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

__declspec(noinline) void from_here(const char* what, const char* words, DWORD code) {
    static EXCEPTION_RECORD record;
    static CONTEXT context;
    static EXCEPTION_POINTERS pointers{&record, &context};
    static Asked a;
    if (!falling) {
        RtlCaptureContext(&context);
        record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
        a.what = what;
        strncpy_s(a.words, words, _TRUNCATE);
        a.pointers = &pointers;
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    give(a);
    end(code);
}

void aborted(int) { from_here("std::terminate or abort", "", 3); }
void pure_call() { from_here("a virtual function that has no body", "", 3); }
void wrong_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) { from_here("a wrong parameter for a function of the C library", "", 3); }

// The words of what was thrown, if it is a std::exception: found as catch would do it.
void words_of(const EXCEPTION_RECORD& r, char* out, std::size_t size) {
    struct Kind { int properties, type, member, base, base_of; };
    __try {
        const auto image = r.ExceptionInformation[3];
        const auto* info = reinterpret_cast<const int*>(r.ExceptionInformation[2]);
        if (!image || !info) return;
        const auto* kinds = reinterpret_cast<const int*>(image + info[3]);
        for (int i = 0; i < kinds[0]; ++i) {
            const auto* k = reinterpret_cast<const Kind*>(image + kinds[1 + i]);
            const auto* name = reinterpret_cast<const char*>(image + k->type + 16);
            if (i == 0) strncpy_s(out, size, name, _TRUNCATE);
            if (std::strcmp(name, ".?AVexception@std@@") || k->base != -1) continue;
            strncpy_s(out, size, reinterpret_cast<const std::exception*>(r.ExceptionInformation[1] + k->member)->what(), _TRUNCATE);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

LONG CALLBACK first_look(EXCEPTION_POINTERS* p) {
    if (p->ExceptionRecord->ExceptionCode != kThrown || p->ExceptionRecord->NumberParameters < 4) return EXCEPTION_CONTINUE_SEARCH;
    thrown.count = RtlCaptureStackBackTrace(0, kFrames, thrown.frame, nullptr);
    thrown.at = now();
    thrown.words[0] = 0;
    words_of(*p->ExceptionRecord, thrown.words, sizeof thrown.words);
    return EXCEPTION_CONTINUE_SEARCH;
}

void room_to_write() {
    ULONG room = 64 * 1024;
    SetThreadStackGuarantee(&room);
}

void stand_ready() {
    AddVectoredExceptionHandler(1, first_look);
    SetUnhandledExceptionFilter(unhandled);
    std::signal(SIGABRT, aborted);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_purecall_handler(pure_call);
    _set_invalid_parameter_handler(wrong_parameter);
}
#endif

template <std::size_t N> void keep(fs::path::value_type (&to)[N], const fs::path& from) { to[from.native().copy(to, N - 1)] = 0; }

std::string bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string utf8(const fs::path& p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}
fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string after(const std::string& text, const std::string& name) {   // the rest of the line that begins with it
    const auto at = text.find("\n" + name);
    if (at == text.npos) return {};
    const auto from = text.find_first_not_of(' ', at + 1 + name.size());
    return text.substr(from, text.find('\n', from) - from);
}

}  // namespace

// ---- in the program that may fall

void watch(const fs::path& root, const char* run, bool window) {
    if (witness) return;
    const auto crash = fs::absolute(root) / "Pipeline/panel/cache/crash";
    std::error_code none;
    fs::create_directories(crash, none);
    keep(folder, crash);
    keep(root_of, fs::absolute(root));
    keep(self, own_path());
    strncpy_s(run_name, run, _TRUNCATE);
    is_window = window;
#ifdef _WIN32   // else: no fall is so hard that the handler does not see it
    if (window) {
        after_a_hard_end(crash);
        const HANDLE file = CreateFileW((crash / "window.run").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (const HANDLE map = file == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, sizeof(Black), nullptr)) {
            if (auto* at = static_cast<Black*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Black)))) {
                std::memcpy(static_cast<void*>(at), &in_memory, sizeof(Black));
                black = at;
            }
            CloseHandle(map);
        }
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
#endif
    black->started = now();
    black->process = GetCurrentProcessId();
    ask = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#ifdef _WIN32
    dumped = CreateEventW(nullptr, TRUE, FALSE, (L"Local\\UzCatalogFell-" + std::to_wstring(GetCurrentProcessId())).c_str());
#endif
    std::atomic<bool> stands = false;
    std::thread([&stands] {
        witness = GetCurrentThreadId();
        char warm[32];
        std::snprintf(warm, sizeof warm, "%.1f", 1.5);   // what the C library sets up at the first use is there
        stands = true;
        for (;;) {
            WaitForSingleObject(ask, INFINITE);
            ResetEvent(ask);
            serve();
            SetEvent(ready);
        }
    }).detach();
    while (!stands) Sleep(0);
    stand_ready();
    note("the program starts");
}

void over() {
    black->process = 0;   // nothing is left for after_a_hard_end()
}

void here(const char* name) {
    room_to_write();
    const int at = thread_count.fetch_add(1) % kThreads;
    threads[at].name = name;
    threads[at].id = GetCurrentThreadId();
}

void note(const char* format, ...) {
    auto& n = black->note[black->notes.fetch_add(1) % kNotes];
    n.at = 0;
    n.thread = GetCurrentThreadId();
    va_list v;
    va_start(v, format);
    std::vsnprintf(n.text, sizeof n.text, format, v);
    va_end(v);
    n.at = now();
}

void now_open(const std::string& model, const char* tab, const char* more) {
    strncpy_s(black->model, model.c_str(), _TRUNCATE);
    strncpy_s(black->tab, tab, _TRUNCATE);
    strncpy_s(black->more, more, _TRUNCATE);
}

void card_of(uz::IRHIDevice* d) {
#ifdef _WIN32
    if (d) through = d->GetBackend() == uz::RHIBackend::DX12 ? L"d3d12" : L"d3d11";
#endif
    device = d;
}
void card_used(std::uint64_t bytes) { black->card_used = bytes; }

void card(HRESULT hr, const char* doing) {
    const bool lost = is_lost(hr);
    if (!lost && !is_full(hr)) return;
    static std::atomic<ULONGLONG> last[2];
    const auto t = GetTickCount64() + 60000;   // never 0
    if (const auto before = last[lost].load(); before && t - before < 60000) return;
    last[lost] = t;
    auto* d = device.load();
    const char* reason = reason_of(lost && d ? d->GetRemovedReason() : hr);
    const auto code = static_cast<unsigned long>(static_cast<std::uint32_t>(hr));
    note("the video card: %s (%08lx, %s)", reason, code, doing);
    Asked a;
#ifdef _WIN32
    static thread_local CONTEXT context;
    static thread_local EXCEPTION_RECORD record;
    static thread_local EXCEPTION_POINTERS pointers;
    pointers = {&record, &context};
    RtlCaptureContext(&context);
    a.pointers = &pointers;
#else
    way_here_of(a);
#endif
    a.what = lost ? "the video card was lost" : "the video card is full";
    std::snprintf(a.words, sizeof a.words, "%s (%08lx, %s)", reason, code, doing);
    a.thread = GetCurrentThreadId();
    a.goes_on = true;
    a.kind = lost ? "card-lost" : "card-full";
    give(a);
}

bool caught(const char* why) {
    Asked a;
    a.what = "an exception ended the program";
    strncpy_s(a.words, why, _TRUNCATE);
    a.thrown = &thrown;
    a.from_throw = true;
    a.thread = GetCurrentThreadId();
    return give(a);
}

// ---- falling on purpose

namespace {
struct Half {   // calls what is not there yet
    Half() { call(); }
    virtual ~Half() = default;
    void call() { body(); }
    virtual void body() = 0;
};
struct Whole : Half { void body() override {} };

#ifdef _WIN32
#pragma warning(suppress : 4717)
__declspec(noinline)
#else
#pragma GCC diagnostic ignored "-Winfinite-recursion"
[[gnu::noinline]]
#endif
int deeper(volatile int* from) {
    volatile int room[1000];
    room[0] = from[0] + 1;
    return deeper(room) + room[0];
}
}  // namespace

void test(const std::string& kind) {
    note("a test of the crash log: %s", kind.c_str());
    if (kind == "memory") *reinterpret_cast<volatile int*>(8) = 1;
    if (kind == "terminate") std::terminate();
    if (kind == "throw") throw std::runtime_error("a test of the crash log");
    if (kind == "purecall") Whole();
    if (kind == "stack") { volatile int from[1] = {}; std::exit(deeper(from)); }
#ifdef _WIN32
    if (kind == "parameter") std::printf(nullptr);
    if (kind == "heap") RaiseFailFastException(nullptr, nullptr, 0);   // as Windows ends a program whose memory is broken: nothing of ours runs any more
#else
    if (kind == "heap") { void* volatile once = std::malloc(100); std::free(once); std::free(once); }   // the C library sees it, and aborts
#endif
    if (kind == "card") {
        card(kLost, "a test");
        over();
        std::exit(0);
    }
    throw std::runtime_error("--crash-test does not know " + kind);
}

// ---- in the one that reads

namespace {

#ifdef _WIN32
struct Symbols {   // of one log
    static constexpr const char* kNone = "  no symbols of that program were found (UzCatalog.pdb beside it); the addresses are below\n";
    HANDLE key = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x5a5a));
    std::map<std::string, DWORD64> bases;
    DWORD64 next = 0x100000000;
    fs::path own, pdb;

    Symbols(const fs::path& program, const std::string& mark) : own(program) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        SymInitializeW(key, L"", FALSE);
        std::error_code none;
        for (const auto& f : fs::directory_iterator(program.parent_path(), none)) {   // a program that was replaced while it ran has its symbols beside it under another name
            if (f.path().extension() != ".pdb") continue;
            SYMSRV_INDEX_INFOW info{sizeof info};
            if (!SymSrvGetFileIndexInfoW(f.path().c_str(), &info, 0)) continue;
            char text[40];
            const auto& g = info.guid;
            std::snprintf(text, sizeof text, "%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
            if (mark == text) pdb = f.path();
        }
    }
    ~Symbols() { SymCleanup(key); }

    DWORD64 base_of(const std::string& module) {
        const auto [at, fresh] = bases.try_emplace(module, 0);
        if (!fresh) return at->second;
        const auto file = from_utf8(module);
        next += 0x40000000;
        if (_wcsicmp(file.filename().c_str(), own.filename().c_str()) == 0) at->second = pdb.empty() ? 0 : SymLoadModuleExW(key, nullptr, pdb.c_str(), nullptr, next, 0x20000000, nullptr, 0);
        else at->second = SymLoadModuleExW(key, nullptr, file.c_str(), nullptr, next, 0, nullptr, 0);
        return at->second;
    }

    struct Name { std::string function, line; };
    std::vector<Name> names(const std::string& module, DWORD64 offset, bool returns) {   // what was put into the function comes first
        const auto short_name = utf8(from_utf8(module).filename());
        char plain[64];
        std::snprintf(plain, sizeof plain, "+%llx", static_cast<unsigned long long>(offset));
        std::vector<Name> out;
        const auto base = module.empty() ? 0 : base_of(module);
        const bool ours = !pdb.empty() && _wcsicmp(from_utf8(module).filename().c_str(), own.filename().c_str()) == 0;
        const DWORD64 at = base + offset - (returns ? 1 : 0);
        alignas(SYMBOL_INFOW) char room[sizeof(SYMBOL_INFOW) + 600 * sizeof(wchar_t)];
        auto& s = *reinterpret_cast<SYMBOL_INFOW*>(room);
        const auto fresh = [&] { std::memset(room, 0, sizeof room); s.SizeOfStruct = sizeof(SYMBOL_INFOW); s.MaxNameLen = 599; };
        IMAGEHLP_LINEW64 l{sizeof l};
        DWORD64 away = 0;
        DWORD column = 0;
        const auto line = [&] { return utf8(fs::path(l.FileName).filename()) + ":" + std::to_string(l.LineNumber); };
        if (ours) {
            DWORD context = 0, index = 0;
            const DWORD within = SymAddrIncludeInlineTrace(key, at);
            if (within && SymQueryInlineTrace(key, at, INLINE_FRAME_CONTEXT_INIT, at, at, &context, &index))
                for (DWORD i = 0; i < within; ++i) {
                    fresh();
                    if (!SymFromInlineContextW(key, at, context + i, &away, &s)) continue;
                    const bool known = SymGetLineFromInlineContextW(key, at, context + i, 0, &column, &l);
                    out.push_back({utf8(fs::path(s.Name)), known ? line() : ""});
                }
        }
        fresh();
        if (base && SymFromAddrW(key, at, &away, &s) && (ours || away < 0x2000)) {
            const bool known = ours && SymGetLineFromAddrW64(key, at, &column, &l);
            out.push_back({utf8(fs::path(s.Name)) + (ours ? "" : "  " + short_name), known ? line() : ""});
        } else out.push_back({short_name.empty() ? "no module" : short_name + plain, ""});
        return out;
    }
};

HMODULE card_library() { return LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }
FARPROC call_of(HMODULE library, const char* name) { return GetProcAddress(library, name); }
std::string card_of_kernel() { return {}; }

std::vector<std::string> own_words() {   // of the command line
    int count = 0;
    LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::string> out;
    for (int i = 0; i < count; ++i) out.push_back(utf8(list[i]));
    LocalFree(list);
    return out;
}

bool asks(const std::string& text) { return MessageBoxW(nullptr, from_utf8(text).c_str(), L"UzCatalog", MB_YESNO | MB_ICONERROR | MB_SETFOREGROUND) == IDYES; }   // yes or no

void wait_for_end(DWORD process) {
    if (const HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, process)) {
        WaitForSingleObject(p, 15000);
        CloseHandle(p);
    }
}
#endif

std::string card_now() {   // of all programs
    if (auto line = card_of_kernel(); !line.empty()) return line;
    const auto library = card_library();
    if (!library) return {};
    struct Memory { unsigned long long total, free, used; } m{};
    void* one = nullptr;
    const auto call = [&](const char* name) { return call_of(library, name); };
    const auto init = reinterpret_cast<int (*)()>(call("nvmlInit_v2"));
    const auto get = reinterpret_cast<int (*)(unsigned, void**)>(call("nvmlDeviceGetHandleByIndex_v2"));
    const auto memory = reinterpret_cast<int (*)(void*, Memory*)>(call("nvmlDeviceGetMemoryInfo"));
    if (!init || !get || !memory || init() || get(0, &one) || memory(one, &m)) return {};
    return card_line(m.total, m.free, m.used);
}

bool is_log(const fs::path& file) { return file.extension() == ".txt" && file.filename().native().size() > 18; }
std::string stem_of(const fs::path& log) { return utf8(log.stem()); }
bool of_window(const fs::path& log) { return stem_of(log).find("-window-") != std::string::npos; }

std::vector<fs::path> logs_in(const fs::path& where) {   // the newest first
    std::vector<fs::path> out;
    std::error_code none;
    for (const auto& f : fs::directory_iterator(where, none)) if (is_log(f.path())) out.push_back(f.path());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.filename() > b.filename(); });
    return out;
}

std::time_t time_of(const fs::path& log) {
    std::tm t{};
    if (std::sscanf(stem_of(log).c_str(), "%4d-%2d-%2d-%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    t.tm_year -= 1900;
    --t.tm_mon;
    t.tm_isdst = -1;
    return std::mktime(&t);
}

}  // namespace

std::string card_line(std::uint64_t total, std::uint64_t free, std::uint64_t used) {   // a card that was just lost has told a use below zero, 2^64 in this number
    if (used > total && free <= total) used = total - free;
    if (!total || used > total) return "Card:     it gave no number for its memory, a moment later\n";
    char text[120];
    std::snprintf(text, sizeof text, "Card:     %.1f of %.1f GB in use by all programs, a moment later\n", used / 1073741824., total / 1073741824.);
    return text;
}

std::optional<fs::path> reader() {
    std::map<std::string, std::string> a;
    const auto words = own_words();
    for (std::size_t i = 1; i + 1 < words.size(); ++i) if (words[i].starts_with("--")) a[words[i]] = words[i + 1];
    if (!a.contains("--fell")) return {};
    const fs::path log = from_utf8(a["--fell"]);
    const auto number = [&](const char* name) { return a.contains(name) ? std::strtoull(a[name].c_str(), nullptr, 10) : 0; };
    const auto process = static_cast<DWORD>(number("--process"));
    try { finish(log, process, static_cast<DWORD>(number("--thread")), number("--pointers")); } catch (const std::exception&) {}   // what was written stays
    if (process) wait_for_end(process);
    return log;
}

void finish(const fs::path& log, [[maybe_unused]] DWORD process, [[maybe_unused]] DWORD thread, [[maybe_unused]] std::uint64_t pointers) {
    std::string dump_line;
#ifdef _WIN32   // else: the dump is a matter of the system
    if (process) {
        if (const HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, process)) {
            auto file = log;
            file.replace_extension(".dmp");
            const HANDLE out = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            MINIDUMP_EXCEPTION_INFORMATION what{thread, reinterpret_cast<EXCEPTION_POINTERS*>(static_cast<std::uintptr_t>(pointers)), TRUE};
            const auto kind = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
            const bool ok = out != INVALID_HANDLE_VALUE && MiniDumpWriteDump(p, process, out, kind, pointers ? &what : nullptr, nullptr, nullptr);
            if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
            dump_line = "Dump:     " + (ok ? utf8(file.filename()) : std::string("could not be written")) + "\n";
            CloseHandle(p);
        }
        if (const HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, (L"Local\\UzCatalogFell-" + std::to_wstring(process)).c_str())) {   // what fell can go
            SetEvent(e);
            CloseHandle(e);
        }
    }
#endif
    auto text = bytes_of(log);
    const auto list = text.find("\nAddresses\n");
    if (list != text.npos && text.find(kUnread) != text.npos) {
        Symbols symbols(own_path(), after(text, "Symbols:"));
        std::istringstream in(text.substr(list + 11));
        struct Row { std::string text; bool ours; };
        std::vector<Row> rows;
        std::string where;
        bool first = true, uncaught = false;
        int number = 0;
        for (std::string line; std::getline(in, line); first = false) {
            unsigned long long address = 0, offset = 0;
            int used = 0;
            if (std::sscanf(line.c_str(), " %llx +%llx %n", &address, &offset, &used) != 2) continue;
            const auto names = symbols.names(line.substr(std::min<std::size_t>(used, line.size())), offset, !first);
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto& n = names[i];
                const bool way_here = n.function.starts_with("catalog::fall::") && n.function != "catalog::fall::test" && n.function.find("deeper") == n.function.npos && n.function.find("Half") == n.function.npos;
                const bool thrower = n.function.starts_with("CxxThrowException") || n.function.starts_with("_CxxThrowException") || n.function == "__cxa_throw";
                uncaught = uncaught || thrower;
                if (way_here || thrower) {   // all until now is how it got from the fault to the log
                    rows.clear();
                    where.clear();
                    number = 0;
                    continue;
                }
                char at[16];
                std::snprintf(at, sizeof at, i + 1 < names.size() ? "      " : "  %2d  ", number);
                rows.push_back({at + n.function + (n.line.empty() ? "" : "  " + n.line), !n.line.empty()});
                if (where.empty() && !n.line.empty() && n.function.find("catalog::") != n.function.npos && !n.function.starts_with("std::")) where = n.function + "  " + n.line;
                if (i + 1 == names.size()) ++number;
            }
        }
        std::string stack;
        for (const auto& r : rows) stack += r.text + "\n";
        if (symbols.pdb.empty()) stack = Symbols::kNone + stack;
        const auto swap = [&](const std::string& old, const std::string& with) { if (const auto at = text.find(old); at != text.npos) text.replace(at, old.size(), with); };
        std::string words;
        if (const auto at = text.find(kLast); uncaught && at != text.npos && text.find("\nWords:") == text.npos) {   // that one ended it
            const auto from = text.find(": ", at) + 2;
            words = "Words:    " + text.substr(from, text.find('\n', from) - from) + "\n";
        }
        swap("Where:    " + std::string(kUnread + 2) + "\n", words + (where.empty() ? "" : "Where:    " + where + "\n"));
        swap("Symbols:", dump_line + card_now() + "Symbols:");
        swap(std::string(kUnread) + "\n", stack);
        std::ofstream(log, std::ios::binary) << text;
    }
    const auto all = logs_in(log.parent_path());
    std::set<std::string> kept;
    for (std::size_t i = 0; i < all.size(); ++i) {
        std::error_code none;
        if (i < kKept) kept.insert(stem_of(all[i]));
        else fs::remove(all[i], none);
    }
    std::error_code none;
    std::vector<fs::path> lone;
    for (const auto& f : fs::directory_iterator(log.parent_path(), none)) if (f.path().extension() == ".dmp" && !kept.contains(utf8(f.path().stem()))) lone.push_back(f.path());
    for (const auto& f : lone) fs::remove(f, none);
}

bool opens_again(const fs::path& log) {
    for (const auto& other : logs_in(log.parent_path())) {
        if (!(other.filename() < log.filename()) || stem_of(other).find("-card-") != std::string::npos) continue;
        if (of_window(other) == of_window(log)) return std::difftime(time_of(log), time_of(other)) >= 60;
    }
    return true;
}

Told told(const fs::path& log) {
    const auto text = bytes_of(log);
    Told out;
    out.log = log;
    if (const auto t = time_of(log)) {
        char when[40];
        std::strftime(when, sizeof when, "%d %b, %H:%M:%S", std::localtime(&t));
        out.when = when;
    }
    out.what = after(text, "What:");
    if (const auto words = after(text, "Words:"); !words.empty()) out.what = words;
    out.where = after(text, "Where:");
    return out;
}

void tell(const fs::path& log) {
    const auto t = told(log);
    const auto text = "The catalogue fell (" + t.when + ").\n\n" + t.what + (t.where.empty() ? "" : "\n" + t.where) + "\n\nThe log: " + utf8(log) + "\n\nIt had fallen less than a minute before, so it was not opened again. Look at the log now?";
    if (asks(text)) open_text(log);
}

std::optional<Told> untold(const fs::path& where) {
    const auto last = from_utf8(bytes_of(where / "seen"));
    for (const auto& log : logs_in(where)) {
        if (!of_window(log)) continue;
        if (log.filename() <= last) return {};
        if (bytes_of(log).find(kUnread) != std::string::npos) finish(log);   // nobody read it at the time
        return told(log);
    }
    return {};
}

void seen(const fs::path& log) { std::ofstream(log.parent_path() / "seen", std::ios::binary) << utf8(log.filename()); }

#ifdef _WIN32
namespace {
bool runs(DWORD process) {
    const HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, process);
    const bool out = p && WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    if (p) CloseHandle(p);
    return out;
}
}  // namespace

void after_a_hard_end(const fs::path& where) {
    const auto file = where / "window.run";
    const auto text = bytes_of(file);
    if (text.size() != sizeof(Black)) return;
    static Black last;
    std::memcpy(static_cast<void*>(&last), text.data(), sizeof last);
    if (!last.process || runs(last.process)) return;
    std::error_code none;
    fs::remove(file, none);
    const wchar_t* local_data = _wgetenv(L"LOCALAPPDATA");
    const auto dump = fs::path(local_data ? local_data : L"") / "CrashDumps" / (fs::path(own_path()).filename().wstring() + L"." + std::to_wstring(last.process) + L".dmp");
    const auto written = fs::last_write_time(dump, none);
    if (none) return;   // somebody ended it, or the computer went off: it did not fall
    const auto at = static_cast<ULONGLONG>(written.time_since_epoch().count());   // of this library the ticks of Windows
    const auto t = local(at);
    char name[120];
    std::snprintf(name, sizeof name, "%04u-%02u-%02u-%02u%02u%02u-window-%lu.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, last.process);
    const HANDLE log = CreateFileW((where / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return;
    const Out out{log};
    head(out, "was ended by Windows", at);
    out("What:     Windows ended it at once, as it does when the memory of a program is broken; it could write nothing itself\n");
    write_open(out, last);
    out("Dump:     %s\n", utf8(dump).c_str());
    write_before(out, last, at);
    CloseHandle(log);
}

#endif

}  // namespace catalog::fall

#ifndef _WIN32   // both are the C++ library's; a throw and a call into nothing come by here first
namespace __cxxabiv1 {
extern "C" void __cxa_throw(void* what, std::type_info* type, void (*destroy)(void*)) {
    catalog::fall::first_look(what, *type);
    static const auto real = reinterpret_cast<decltype(&__cxa_throw)>(dlsym(RTLD_NEXT, "__cxa_throw"));
    real(what, type, destroy);
    __builtin_unreachable();
}
extern "C" void __cxa_pure_virtual() {
    catalog::fall::pure_call();
    std::abort();
}
}  // namespace __cxxabiv1
#endif
