// Tests of what the POSIX branches use in place of BCrypt, MoveFileEx and CreateProcess in a job object.
#include "uzasset/posix.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

#include <cstdlib>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace posix = uzasset::posix;
using namespace std::chrono_literals;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string sha256(const std::string& text, std::size_t step) {
    posix::Sha256 hash;
    for (std::size_t at = 0; at < text.size(); at += step) hash.update(text.data() + at, std::min(step, text.size() - at));
    return hash.hex();
}

posix::Command shell(const std::string& script, std::chrono::milliseconds timeout = 20s) {
    posix::Command command;
    command.argv = {"sh", "-c", script};
    command.input = "";
    command.timeout = timeout;
    return command;
}

int start_error(const posix::Command& command) {
    try {
        posix::run(command);
    } catch (const posix::StartError& e) {
        return e.code().value();
    }
    return 0;
}

bool alive(pid_t pid) { return ::kill(pid, 0) == 0; }

bool gone_within(pid_t pid, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (alive(pid) && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(5ms);
    return !alive(pid);
}

pid_t pid_in(const fs::path& path) {
    for (int i = 0; i < 1000; ++i) {
        const std::string text = read(path);
        if (text.ends_with('\n')) return static_cast<pid_t>(std::stol(text));
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("no pid in " + path.string());
}

void test_sha256() { // FIPS 180-4 examples, and lengths around the padding boundary
    for (std::size_t step : {1u, 7u, 64u, 1000u}) {
        check(sha256("", step) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of nothing");
        check(sha256("abc", step) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc");
        check(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", step) ==
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256 of 56 bytes");
        check(sha256(std::string(1000000, 'a'), step == 1 ? 63 : step) ==
                  "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "SHA-256 of a million bytes");
    }
    for (std::size_t n : {55u, 56u, 63u, 64u, 65u, 119u, 120u, 128u})
        check(sha256(std::string(n, 'x'), 1) == sha256(std::string(n, 'x'), n), "SHA-256 does not depend on the pieces: " + std::to_string(n));
}

void test_files(const fs::path& dir) {
    posix::write_new_file(dir / "a", "one", 3, "a");
    bool refused = false;
    try {
        posix::write_new_file(dir / "a", "two", 3, "a");
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused && read(dir / "a") == "one", "an existing file is not written over");
    posix::write_new_file(dir / "b", "two", 3, "b");
    check(!posix::move_no_replace(dir / "b", dir / "a") && read(dir / "a") == "one" && read(dir / "b") == "two", "a move never replaces a file");
    check(posix::listed_before("a10", "a2") && posix::listed_before("B", "a_") == false && posix::listed_before("Z", "_") &&
              posix::listed_before("A", "a") && !posix::listed_before("a", "A") && !posix::listed_before("a", "a") && posix::listed_before("a", "ab"),
          "names in the order of an NTFS folder");
    check(posix::move_no_replace(dir / "b", dir / "c") && read(dir / "c") == "two" && !fs::exists(dir / "b"), "a move to a free name");
    fs::create_directories(dir / "from/inside");
    fs::create_directories(dir / "taken");
    check(!posix::move_no_replace(dir / "from", dir / "taken") && fs::exists(dir / "from/inside"), "a move never replaces a folder");
    check(posix::move_no_replace(dir / "from", dir / "to") && fs::exists(dir / "to/inside"), "a folder moves whole");
    check(posix::staging_path(dir / "x") != posix::staging_path(dir / "x"), "staging names differ");
}

void test_run(const fs::path& dir) {
    posix::Outcome r = posix::run(shell("echo out; echo err >&2; exit 3"));
    check(r.exit_code == 3 && !r.timed_out, "the exit code");
    check(r.out == "out\nerr\n" && r.err.empty(), "stdout and stderr together, in order");

    posix::Command split = shell("cat; echo err >&2; echo $UZ_NAME; pwd");
    split.split_stderr = true;
    split.input = std::string(300000, 'i');
    split.variable = "UZ_NAME";
    split.value = "a value";
    split.cwd = dir;
    r = posix::run(split);
    check(r.out == *split.input + "a value\n" + fs::canonical(dir).string() + "\n" && r.err == "err\n",
          "standard input, the added variable, the folder and a separate stderr");

    posix::Command unread = shell("exit 0");
    unread.input = std::string(4 << 20, 'i');
    check(posix::run(unread).exit_code == 0, "a program that ignores its input ends normally");

    posix::Command logged = shell("echo out; echo err >&2");
    logged.log = dir / "tool.log";
    r = posix::run(logged);
    check(r.out.empty() && read(logged.log) == "out\nerr\n", "the log receives both streams");

    check(posix::run(shell("kill -SEGV $$")).exit_code == -SIGSEGV, "a signal is a negative exit code");
    check(posix::run(shell("head -c 5000000 /dev/zero")).out.size() == 5000000, "a long output arrives whole");

    posix::Command missing;
    missing.argv = {"uzasset-no-such-program"};
    missing.timeout = 5s;
    check(start_error(missing) == ENOENT, "a missing program is a start error");
    missing.argv = {dir.string()};
    check(start_error(missing) == EACCES, "a folder is not a program");
    posix::Command nowhere = shell("true");
    nowhere.cwd = dir / "absent";
    check(start_error(nowhere) == ENOENT, "a missing folder is a start error");

    ::signal(SIGCHLD, SIG_IGN); // as some launchers leave it
    check(posix::run(shell("exit 7")).exit_code == 7, "the exit code survives an ignored SIGCHLD");
}

void test_process() {
    const pid_t mine = ::getpid();
    ::setenv("UZ_SECRET", "s", 1);
    posix::Launch launch;
    launch.argv = {"sh", "-c", "test -z \"$UZ_SECRET\" && test -z \"$(cat)\" && sleep 0.3; exit 5"};
    launch.hidden = "UZ_SECRET";
    posix::Process process(launch);
    check(process && process.id() > 0 && process.id() != mine, "a process has its number");
    check(!process.wait(0ms) && process.wait(10s) && process.end() == 5 && !process, "waiting for a program, and its exit code");
    ::unsetenv("UZ_SECRET");

    launch.argv = {"sleep", "60"};
    posix::Process first(launch);
    const int id = first.id();
    posix::Process second(std::move(first));
    check(!first && second.id() == id && alive(id), "a moved process goes on");
    check(second.end() == -SIGKILL && !alive(id), "end() kills what still runs");

    launch.argv = {"sh", "-c", "ulimit -d; ulimit -s; ulimit -c"};
    launch.memory_limit = 64u << 20;
    int ends[2];
    check(::pipe(ends) == 0, "a pipe");
    launch.out = ends[1];
    posix::Process limited(launch);
    ::close(ends[1]);
    check(limited.wait(10s) && limited.end() == 0, "a limited program runs");
    char text[64]{};
    check(::read(ends[0], text, sizeof text - 1) > 0 && std::string(text) == "65536\n1024\n0\n", "the memory, stack and core limits");
    ::close(ends[0]);
}

void test_whole_tree(const fs::path& dir) {
    const auto started = std::chrono::steady_clock::now();
    posix::Outcome r = posix::run(shell("echo begun; sleep 60 & echo $! > '" + (dir / "late").string() + "'; wait", 400ms));
    check(r.timed_out && r.out == "begun\n" && std::chrono::steady_clock::now() - started < 10s, "a timeout keeps the output and does not wait");
    check(gone_within(pid_in(dir / "late"), 2s), "a timeout kills what the program started");

    posix::Command left = shell("sleep 60 & echo $! > '" + (dir / "left").string() + "'");
    left.log = dir / "left.log";
    check(posix::run(left).exit_code == 0 && gone_within(pid_in(dir / "left"), 2s), "what a finished program leaves behind is killed");
    r = posix::run(shell("sleep 60 & echo done", 20s));
    check(r.out == "done\n" && !r.timed_out && r.seconds < 10, "a program is over when it ends, not when what it left closes the output");

    // The launcher itself is killed, alone or with its guard (`pkill` by our name): neither the program nor what it started
    // may outlive it.
    for (const int signal : {SIGKILL, SIGTERM}) {
        fs::remove(dir / "program");
        fs::remove(dir / "grandchild");
        const pid_t launcher = ::fork();
        if (launcher == 0) {
            posix::run(shell("echo $$ > '" + (dir / "program").string() + "'; sleep 60 & echo $! > '" + (dir / "grandchild").string() + "'; wait", 60s));
            ::_exit(0);
        }
        const pid_t program = pid_in(dir / "program"), grandchild = pid_in(dir / "grandchild");
        check(alive(program) && alive(grandchild), "both run while the launcher lives");
        const std::string task = "/proc/" + std::to_string(launcher) + "/task/" + std::to_string(launcher) + "/children";
        std::istringstream children(read(task));
        if (signal == SIGTERM)
            for (pid_t child; children >> child;)
                if (child != program) ::kill(child, signal);
        ::kill(launcher, signal);
        ::waitpid(launcher, nullptr, 0);
        check(gone_within(program, 2s) && gone_within(grandchild, 2s), "both die with a killed launcher");
    }
}

// A program in a group of its own must not read our terminal: the kernel would stop it.
void test_terminal() {
    const posix::Descriptor terminal(::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)), ours(::dup(STDIN_FILENO));
    check(terminal && ::grantpt(terminal.get()) == 0 && ::unlockpt(terminal.get()) == 0, "a terminal");
    const posix::Descriptor side(::open(::ptsname(terminal.get()), O_RDWR | O_NOCTTY | O_CLOEXEC));
    ::dup2(side.get(), STDIN_FILENO);
    posix::Command command = shell("read x; echo \"got <$x>\"", 5s);
    command.input.reset();
    const posix::Outcome r = posix::run(command);
    ::dup2(ours.get(), STDIN_FILENO);
    check(!r.timed_out && r.out == "got <>\n", "a program finds no input, not our terminal");
}

} // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / ("uzasset-posix-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    try {
        test_sha256();
        test_files(dir);
        test_run(dir);
        test_process();
        test_whole_tree(dir);
        test_terminal();
    } catch (const std::exception& e) {
        check(false, std::string("no exception: ") + e.what());
    }
    fs::remove_all(dir);
    std::cout << (failures ? std::to_string(failures) + " failure(s)" : std::string("posix tests passed")) << '\n';
    return failures ? 1 : 0;
}
