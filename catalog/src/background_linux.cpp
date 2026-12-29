// Helper programs and watched folders on Linux: both are file descriptors here (pidfd, inotify).
#include "background.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>

namespace catalog {

Child::~Child() {
    if (group_ > 0) kill(-group_, SIGKILL);   // ends whatever still runs in it
    if (running()) {
        waitpid(group_, nullptr, 0);
        CloseHandle(process_);
    }
}

bool Child::start(const std::wstring& command, const std::filesystem::path& folder, const std::filesystem::path& log) {
    if (running()) return false;
    std::vector<std::string> words;   // as a command line is taken apart: by spaces, except between quotes
    bool quoted = false, open = false;
    for (const char c : std::filesystem::path(command).string()) {
        if (c == '"') { quoted = !quoted; if (!open) { words.emplace_back(); open = true; } continue; }
        if (c == ' ' && !quoted) { open = false; continue; }
        if (!open) { words.emplace_back(); open = true; }
        words.back() += c;
    }
    if (words.empty()) return false;
    std::vector<char*> list;
    for (auto& w : words) list.push_back(w.data());
    list.push_back(nullptr);
    int told[2];   // closed when the program has started; says why when it has not
    if (pipe2(told, O_CLOEXEC)) return false;
    const pid_t parent = getpid(), pid = fork();
    if (pid == 0) {   // only calls that a copy of a program with threads may make
        setpgid(0, 0);
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
        setpriority(PRIO_PROCESS, 0, 10);
        const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644), nothing = ::open("/dev/null", O_RDONLY);
        dup2(nothing, 0);
        dup2(out < 0 ? nothing : out, 1);
        dup2(out < 0 ? nothing : out, 2);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (chdir(folder.c_str()) == 0) execvp(list[0], list.data());
        const int why = errno;
        (void)!write(told[1], &why, sizeof why);
        _exit(127);
    }
    close(told[1]);
    int why = 0;
    const bool failed = pid < 0 || read(told[0], &why, sizeof why) > 0;
    close(told[0]);
    if (pid < 0) return false;
    setpgid(pid, pid);
    const int process = failed ? -1 : static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (process < 0) {
        kill(-pid, SIGKILL);
        waitpid(pid, nullptr, 0);
        return false;
    }
    group_ = pid;
    process_ = process;
    return true;
}

std::optional<DWORD> Child::finished() {
    if (!running() || WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) return {};
    kill(-group_, SIGKILL);   // what it left behind, while the number is still its own
    int state = 0;
    while (waitpid(group_, &state, 0) < 0 && errno == EINTR) {}
    CloseHandle(process_);
    process_ = -1;
    group_ = 0;
    return WIFEXITED(state) ? static_cast<DWORD>(WEXITSTATUS(state)) : 128 + WTERMSIG(state);   // as a shell says it
}

constexpr std::uint32_t kChanges = IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_ONLYDIR | IN_EXCL_UNLINK;

FolderWatch::FolderWatch(const std::filesystem::path& folder) : top_(folder), event_(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) { listen({}); }
FolderWatch::~FolderWatch() { CloseHandle(event_); }

bool FolderWatch::listen(const std::filesystem::path& below) {   // one folder at a time is watched here: this one, and all that are in it
    const int watch = inotify_add_watch(event_, (top_ / below).c_str(), kChanges);
    if (watch < 0) return false;
    folders_[watch] = below;
    bool found = false;
    std::error_code none;
    for (std::filesystem::directory_iterator at(top_ / below, none), end; !none && at != end; at.increment(none)) {
        const auto name = below / at->path().filename();
        if (at->is_directory(none) && !at->is_symlink(none)) found |= listen(name);
        else found = found || matters(name.wstring());
    }
    return found;
}

bool FolderWatch::changed() {
    bool found = false;
    alignas(inotify_event) char buffer[32768];
    for (ssize_t bytes; (bytes = read(event_, buffer, sizeof buffer)) > 0;)
        for (ssize_t at = 0; at < bytes;) {
            const auto& e = *reinterpret_cast<const inotify_event*>(buffer + at);
            at += static_cast<ssize_t>(sizeof e) + e.len;
            if (e.mask & IN_Q_OVERFLOW) { found = true; continue; }   // more changes than are kept
            const auto folder = folders_.find(e.wd);
            if (folder == folders_.end()) continue;
            if (e.mask & IN_IGNORED) { folders_.erase(folder); continue; }
            if (!e.len) continue;
            const auto name = folder->second / e.name;
            if (!(e.mask & IN_ISDIR)) found = found || (!(e.mask & IN_CREATE) && matters(name.wstring()));   // one that was made is told of again when it is written
            else if (e.mask & (IN_CREATE | IN_MOVED_TO)) found |= listen(name);                               // with what was put into it before it was watched
        }
    return found;
}

}  // namespace catalog
