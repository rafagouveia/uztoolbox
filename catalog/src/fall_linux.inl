// Part of fall.cpp: what it asks of Linux. A fall is a signal here; the thread that gets it writes down its own way there, on a stack of its own, and the witness does the rest.

constexpr DWORD kEpochDays = 24 * 60 * 60;
constexpr ULONGLONG kSecond = 10'000'000;   // of now()

// The results of Vulkan.
constexpr HRESULT kLost = -4;
bool is_lost(HRESULT hr) { return hr == kLost; }
bool is_full(HRESULT hr) { return hr == -1 || hr == -2; }
const char* reason_of(HRESULT why) {
    switch (why) {
    case kLost: return "VK_ERROR_DEVICE_LOST: it took too long over what this program sent, or its driver fell";
    case -2: return "VK_ERROR_OUT_OF_DEVICE_MEMORY: it has no room";
    case -1: return "VK_ERROR_OUT_OF_HOST_MEMORY: this computer has no room";
    case 0: return "the card says that nothing is wrong with it";
    default: return "a reason that this program does not know";
    }
}

struct SYSTEMTIME { unsigned wYear, wMonth, wDay, wHour, wMinute, wSecond, wMilliseconds; };

DWORD GetCurrentThreadId() { return static_cast<DWORD>(gettid()); }
ULONGLONG now() {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    return static_cast<ULONGLONG>(t.tv_sec) * kSecond + static_cast<ULONGLONG>(t.tv_nsec) / 100;
}
void put(HANDLE file, const char* text, std::size_t size) { (void)!write(file, text, size); }

long from_utc = 0;   // seconds; asked at the start: the C library takes a lock for it
char mark[80];       // of this program and of its symbols: what the linker calls its build id
std::time_t built = 0;

SYSTEMTIME utc_of(ULONGLONG at) {
    const auto seconds = at / kSecond;
    const std::chrono::year_month_day day{std::chrono::sys_days{std::chrono::days{seconds / kEpochDays}}};
    const auto left = static_cast<unsigned>(seconds % kEpochDays);
    return {static_cast<unsigned>(static_cast<int>(day.year())), static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()), left / 3600, left / 60 % 60, left % 60, static_cast<unsigned>(at % kSecond / 10'000)};
}
SYSTEMTIME local(ULONGLONG at) { return utc_of(at + static_cast<ULONGLONG>(from_utc) * kSecond); }
SYSTEMTIME built_at() { return local(static_cast<ULONGLONG>(built) * kSecond); }

const char* meaning(int signal, const void* address, const void* stack) {
    switch (signal) {
    case SIGSEGV: {   // the pages under a full stack are no memory either
        const auto at = reinterpret_cast<std::uintptr_t>(address), top = reinterpret_cast<std::uintptr_t>(stack);
        return address && at + 65536 > top && at < top + 65536 ? "the stack is full" : "memory that is not there (access violation)";
    }
    case SIGBUS: return "a page that could not be read from the disk";
    case SIGILL: return "an instruction that does not exist";
    case SIGFPE: return "a division by zero";
    case SIGTRAP: return "a breakpoint";
    default: return "std::terminate or abort";
    }
}

void write_fault(const Out& out, const Asked& a) {
    if (!a.signal) return;
    if (a.signal == SIGSEGV || a.signal == SIGBUS) out(", %s at %016llx", a.written ? "it was written" : "it was read", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(a.address)));
    out(", signal %d", a.signal);
}

double kilobytes(const char* file, const char* name) {   // the number behind a name in one of the lists of the kernel
    static char text[8192];
    const int in = open(file, O_RDONLY | O_CLOEXEC);
    if (in < 0) return 0;
    const auto size = read(in, text, sizeof text - 1);
    close(in);
    text[std::max<ssize_t>(size, 0)] = 0;
    const char* at = std::strstr(text, name);
    return at ? static_cast<double>(std::strtoull(at + std::strlen(name), nullptr, 10)) : 0;
}
void write_memory(const Out& out) {
    constexpr double gb = 1024. * 1024;
    constexpr const char *kSelf = "/proc/self/status", *kAll = "/proc/meminfo";
    out("Program:  %.2f GB of memory, %.2f GB of the video card\n", (kilobytes(kSelf, "\nRssAnon:") + kilobytes(kSelf, "\nVmSwap:")) / gb, black->card_used / (gb * 1024));
    out("Machine:  %.1f of %.1f GB of memory free, and %.1f GB to swap to\n", kilobytes(kAll, "\nMemAvailable:") / gb, kilobytes(kAll, "MemTotal:") / gb, kilobytes(kAll, "\nSwapFree:") / gb);
}
void write_mark(const Out& out) { out("%s", mark); }

int frames_of(const Asked& a, DWORD64* out) {
    for (int i = 0; i < a.count; ++i) out[i] = reinterpret_cast<DWORD64>(a.frame[i]);
    return a.count;
}
const char* module_of(DWORD64 frame, DWORD64& base) {
    dl_find_object found{};
    if (_dl_find_object(reinterpret_cast<void*>(frame), &found)) return "";
    base = found.dlfo_link_map->l_addr;
    return *found.dlfo_link_map->l_name ? found.dlfo_link_map->l_name : self;   // the program itself has no name there
}

void serve() {   // the witness: a fall or a fault was told
    static char path[kPath + 100], process[16];
    static pid_t last = 0;
    if (last) waitpid(last, nullptr, WNOHANG);
    const auto at = now();
    const auto t = local(at);
    mkdir(folder, 0755);
    std::snprintf(path, sizeof path, "%s/%04u-%02u-%02u-%02u%02u%02u-%s-%u.txt", folder, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, asked.goes_on ? asked.kind : run_name, GetCurrentProcessId());
    const HANDLE file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (file < 0) return;
    write_log(file, at);
    fsync(file);
    close(file);
    std::snprintf(process, sizeof process, "%u", GetCurrentProcessId());
    const char* list[16] = {self, "--root", root_of, "--fell", path};
    int n = 5;
    const auto add = [&](std::initializer_list<const char*> words) { for (const auto* w : words) list[n++] = w; };
    if (!asked.goes_on) add({"--process", process});
    if (!asked.goes_on && is_window) {
        add({"--again"});
        if (black->model[0]) add({"--model", black->model});
        if (black->tab[0]) add({"--tab", black->tab});
    }
    posix_spawnattr_t how;
    posix_spawnattr_init(&how);
    posix_spawnattr_setflags(&how, POSIX_SPAWN_SETSID);   // what ends this program and its helpers does not end the one that reads
    if (posix_spawn(&last, self, nullptr, &how, const_cast<char**>(list), environ)) last = 0;
}

bool give(const Asked& a);

void way_here_of(Asked& a) { a.count = backtrace(a.frame, kFrames); }

void fell(int signal, siginfo_t* info, void* context) {
    static Asked a;   // the stack may be full
    if (!falling) {
        const auto& registers = static_cast<const ucontext_t*>(context)->uc_mcontext;
#ifdef __x86_64__
        void *const at = reinterpret_cast<void*>(registers.gregs[REG_RIP]), *const stack = reinterpret_cast<void*>(registers.gregs[REG_RSP]);
        a.written = registers.gregs[REG_ERR] & 2;
#else
        void *const at = reinterpret_cast<void*>(registers.pc), *const stack = reinterpret_cast<void*>(registers.sp);
#endif
        a.what = meaning(signal, info->si_addr, stack);
        a.signal = signal;
        a.address = info->si_addr;
        way_here_of(a);
        if (signal != SIGABRT)   // abort() is called: how it came to that is the way until there. A fault is where the processor stood
            for (int i = 0; i < a.count; ++i) if (a.frame[i] == at) { a.count -= i; std::memmove(a.frame, a.frame + i, a.count * sizeof(void*)); break; }
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    give(a);
    std::signal(signal, SIG_DFL);   // it ends as it would have without us: the system keeps its dump, where it is told to
    raise(signal);
}

[[gnu::noinline]] void from_here(const char* what, const char* words) {
    static Asked a;
    if (!falling) {
        a.what = what;
        strncpy_s(a.words, words, _TRUNCATE);
        way_here_of(a);
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    give(a);
    std::signal(SIGABRT, SIG_DFL);
    std::abort();
}
void pure_call() { from_here("a virtual function that has no body", ""); }
void terminated() { std::current_exception() ? from_here("an exception that nobody caught", thrown.words) : from_here("std::terminate or abort", ""); }

void first_look(void* what, const std::type_info& type) {   // at everything that is thrown
    thrown.count = backtrace(thrown.frame, kFrames);
    thrown.at = now();
    const std::type_info& usual = typeid(std::exception);
    const bool speaks = usual.__do_catch(&type, &what, 1);   // as catch would find it
    strncpy_s(thrown.words, speaks ? static_cast<const std::exception*>(what)->what() : type.name(), _TRUNCATE);
}

struct Room {   // for the handler, where the stack of the thread is full
    char bytes[65536];
    Room() { const stack_t own{bytes, 0, sizeof bytes}; sigaltstack(&own, nullptr); }
    ~Room() { const stack_t none{nullptr, SS_DISABLE, 0}; sigaltstack(&none, nullptr); }
};
void room_to_write() { static thread_local const auto room = std::make_unique<Room>(); }

std::string mark_of(const fs::path& file) {   // the build id of a program or of its symbols
    std::ifstream in(file, std::ios::binary);
    const auto take = [&](std::uint64_t at, auto& to) { return static_cast<bool>(in.seekg(static_cast<std::streamoff>(at)).read(reinterpret_cast<char*>(&to), sizeof to)); };
    Elf64_Ehdr head;
    if (!take(0, head) || std::memcmp(head.e_ident, ELFMAG, SELFMAG) || head.e_ident[EI_CLASS] != ELFCLASS64) return {};
    for (int i = 0; i < head.e_shnum; ++i) {
        Elf64_Shdr part;
        Elf64_Nhdr note;
        if (!take(head.e_shoff + i * sizeof part, part)) break;
        if (part.sh_type != SHT_NOTE || !take(part.sh_offset, note) || note.n_type != NT_GNU_BUILD_ID || note.n_namesz != 4 || note.n_descsz > 32) continue;
        std::string out;
        for (unsigned k = 0; k < note.n_descsz; ++k) {
            unsigned char b = 0;
            char two[3];
            take(part.sh_offset + sizeof note + 4 + k, b);
            std::snprintf(two, sizeof two, "%02x", b);
            out += two;
        }
        return out;
    }
    return {};
}

void stand_ready() {   // of what a fall needs, all is there before
    const auto t = std::time(nullptr);
    std::tm here_{};
    localtime_r(&t, &here_);
    from_utc = here_.tm_gmtoff;
    struct stat about{};
    if (!stat(self, &about)) built = about.st_mtime;
    strncpy_s(mark, mark_of(self).c_str(), _TRUNCATE);
    void* first[1];
    backtrace(first, 1);   // the C library loads what it needs at the first call
    std::set_terminate(terminated);
    struct sigaction how{};
    how.sa_sigaction = fell;
    how.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&how.sa_mask);
    for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT}) sigaction(signal, &how, nullptr);
}

// ---- in the one that reads

struct Symbols {   // of one log: read by addr2line of binutils
    static constexpr const char* kNone = "  no symbols of that program were found (UzCatalog.debug beside it, and addr2line of binutils); the addresses are below\n";
    fs::path own, pdb;

    Symbols(const fs::path& program, const std::string& wanted) : own(program) {
        std::vector<fs::path> all{program};   // it may hold them itself
        std::error_code none;
        for (const auto& f : fs::directory_iterator(program.parent_path(), none)) if (f.path().extension() == ".debug") all.insert(all.begin(), f.path());
        for (const auto& f : all) if (pdb.empty() && !wanted.empty() && mark_of(f) == wanted) pdb = f;
        if (!pdb.empty() && lines(pdb, 0).empty()) pdb.clear();
    }

    struct Name { std::string function, line; };
    static std::vector<std::string> lines(const fs::path& file, DWORD64 at) {
        std::string quoted = "'";
        for (const char c : file.string()) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
        char address[40];
        std::snprintf(address, sizeof address, "' 0x%llx 2>/dev/null", static_cast<unsigned long long>(at));
        std::vector<std::string> out;
        FILE* tool = popen(("addr2line -Cfi -e " + quoted + address).c_str(), "r");
        if (!tool) return out;
        std::string line;
        for (int c; (c = std::fgetc(tool)) != EOF;) if (c == '\n') out.push_back(std::exchange(line, {})); else line += static_cast<char>(c);
        pclose(tool);
        return out;
    }
    static std::string without_arguments(std::string name) {
        name = name.substr(0, name.find(" ["));   // a copy that the compiler made
        const auto end = name.rfind(')');
        if (end == name.npos || (end + 1 != name.size() && name.substr(end + 1) != " const")) return name;
        int deep = 0;
        for (auto i = end + 1; i-- > 0;) {
            deep += name[i] == ')' ? 1 : name[i] == '(' ? -1 : 0;
            if (!deep) return i ? name.substr(0, i) : name;
        }
        return name;
    }
    std::vector<Name> names(const std::string& module, DWORD64 offset, bool returns) {   // what was put into the function comes first
        const fs::path file = module;
        const bool ours = !pdb.empty() && file == own;
        char plain[64];
        std::snprintf(plain, sizeof plain, "+%llx", static_cast<unsigned long long>(offset));
        std::vector<Name> out;
        const auto said = module.empty() ? std::vector<std::string>() : lines(ours ? pdb : file, offset - (returns ? 1 : 0));
        for (std::size_t i = 0; i + 1 < said.size(); i += 2) {
            if (said[i].starts_with("??")) continue;
            const auto place = said[i + 1].substr(0, said[i + 1].find(" ("));
            const bool known = ours && !place.starts_with("??") && !place.ends_with(":?");
            out.push_back({without_arguments(said[i]) + (ours ? "" : "  " + file.filename().string()), known ? fs::path(place).filename().string() : ""});
        }
        if (out.empty()) out.push_back({module.empty() ? "no module" : file.filename().string() + plain, ""});
        return out;
    }
};

void* card_library() { return dlopen("libnvidia-ml.so.1", RTLD_NOW); }
void* call_of(void* library, const char* name) { return dlsym(library, name); }
std::string card_of_kernel() {   // the largest one that it looks after itself (amdgpu)
    std::uint64_t used = 0, total = 0;
    std::error_code none;
    for (const auto& card : fs::directory_iterator("/sys/class/drm", none)) {
        std::uint64_t u = 0, t = 0;
        std::ifstream(card.path() / "device/mem_info_vram_used") >> u;
        std::ifstream(card.path() / "device/mem_info_vram_total") >> t;
        if (t > total) { total = t; used = u; }
    }
    return total ? card_line(total, total - std::min(used, total), used) : std::string();
}

bool asks(const std::string& text) {   // yes or no
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No"}, {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Yes"}};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, nullptr, "UzCatalog", text.c_str(), 2, buttons, nullptr};
    int said = 0;
    return SDL_ShowMessageBox(&box, &said) && said == 1;
}

std::vector<std::string> own_words() {   // of the command line
    std::vector<std::string> out;
    std::ifstream in("/proc/self/cmdline", std::ios::binary);
    for (std::string word; std::getline(in, word, '\0');) out.push_back(word);
    return out;
}

void wait_for_end(DWORD process) {
    const HANDLE p = static_cast<HANDLE>(syscall(SYS_pidfd_open, process, 0));
    if (p < 0) return;
    WaitForSingleObject(p, 15000);
    CloseHandle(p);
}
