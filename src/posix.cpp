#include "uzasset/posix.hpp"

#ifndef _WIN32

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include <cpuid.h>
#include <fcntl.h>
#include <immintrin.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace uzasset::posix {
namespace {

// ---- SHA-256: UzPainter's src/uzp_core/manifest/sha256.cpp ----

constexpr std::array<std::uint32_t, 64> kRound = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

// Whether the processor has the SHA instructions, and the SSE4.1 and SSSE3 ones block_sha also uses.
bool has_sha() {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (__get_cpuid(1, &a, &b, &c, &d) == 0 || (c & bit_SSSE3) == 0 || (c & bit_SSE4_1) == 0) return false;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) != 0 && (b & bit_SHA) != 0;
}

__attribute__((target("sha,sse4.1,ssse3"))) void block_sha(std::array<std::uint32_t, 8>& state, const std::uint8_t* block) {
    const auto load = [](const void* from) __attribute__((target("sha,sse4.1,ssse3"))) {
        return _mm_loadu_si128(static_cast<const __m128i*>(from));
    };
    const __m128i big_endian = _mm_set_epi64x(0x0c0d0e0f08090a0b, 0x0405060700010203);
    // The instructions keep the state as (a, b, e, f) and (c, d, g, h).
    const __m128i cdab = _mm_shuffle_epi32(load(&state[0]), 0xB1);
    const __m128i efgh = _mm_shuffle_epi32(load(&state[4]), 0x1B);
    const __m128i abef_before = _mm_alignr_epi8(cdab, efgh, 8);
    const __m128i cdgh_before = _mm_blend_epi16(efgh, cdab, 0xF0);
    __m128i abef = abef_before, cdgh = cdgh_before;
    __m128i w[4];
    for (int i = 0; i < 4; ++i) w[i] = _mm_shuffle_epi8(load(block + 16 * i), big_endian);
    for (int r = 0; r < 16; ++r) {
        __m128i& words = w[r & 3];
        if (r >= 4) {
            const __m128i last = w[(r + 3) & 3];
            const __m128i sum = _mm_add_epi32(_mm_sha256msg1_epu32(words, w[(r + 1) & 3]), _mm_alignr_epi8(last, w[(r + 2) & 3], 4));
            words = _mm_sha256msg2_epu32(sum, last);
        }
        const __m128i keyed = _mm_add_epi32(words, load(&kRound[static_cast<std::size_t>(4 * r)]));
        cdgh = _mm_sha256rnds2_epu32(cdgh, abef, keyed);
        abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(keyed, 0x0E));
    }
    const __m128i feba = _mm_shuffle_epi32(_mm_add_epi32(abef, abef_before), 0x1B);
    const __m128i dchg = _mm_shuffle_epi32(_mm_add_epi32(cdgh, cdgh_before), 0xB1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&state[0]), _mm_blend_epi16(feba, dchg, 0xF0));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&state[4]), _mm_alignr_epi8(dchg, feba, 8));
}

// A rename is durable once its folder is flushed; a file system without that keeps the rename all the same.
void flush_folder(const std::filesystem::path& folder) {
    const int fd = ::open(folder.empty() ? "." : folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    ::fsync(fd);
    ::close(fd);
}

} // namespace

Sha256::Sha256()
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::block(const std::uint8_t* bytes) {
    static const bool sha = has_sha();
    if (sha) return block_sha(state_, bytes);
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i)
        w[i] = std::uint32_t{bytes[4 * i]} << 24 | std::uint32_t{bytes[4 * i + 1]} << 16 | std::uint32_t{bytes[4 * i + 2]} << 8 | bytes[4 * i + 3];
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kRound[i] + w[i];
        const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    const std::array<std::uint32_t, 8> round{a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i) state_[i] += round[i];
}

void Sha256::update(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    length_ += size;
    while (size > 0) {
        if (buffered_ == 0 && size >= buffer_.size()) { // whole blocks are hashed where they are
            block(bytes);
            bytes += buffer_.size();
            size -= buffer_.size();
            continue;
        }
        const std::size_t take = std::min(size, buffer_.size() - buffered_);
        std::memcpy(buffer_.data() + buffered_, bytes, take);
        buffered_ += take;
        bytes += take;
        size -= take;
        if (buffered_ == buffer_.size()) {
            block(buffer_.data());
            buffered_ = 0;
        }
    }
}

std::string Sha256::hex() {
    const std::uint64_t bits = length_ * 8;
    static constexpr std::array<std::uint8_t, 64> padding{0x80};
    update(padding.data(), 1 + (buffer_.size() + 55 - buffered_) % buffer_.size());
    std::array<std::uint8_t, 8> length{};
    for (std::size_t i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
    update(length.data(), length.size());
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint32_t word : state_)
        for (int shift = 28; shift >= 0; shift -= 4) out += digits[word >> shift & 15];
    return out;
}

void random_bytes(void* out, std::size_t size) {
    auto* bytes = static_cast<unsigned char*>(out);
    while (size > 0) {
        const ssize_t n = ::getrandom(bytes, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("getrandom failed");
        bytes += n;
        size -= static_cast<std::size_t>(n);
    }
}

std::filesystem::path staging_path(const std::filesystem::path& target) {
    static std::atomic<std::uint64_t> sequence{0};
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::filesystem::path out = target;
    out += ".uzasset-" + std::to_string(::getpid()) + "-" + std::to_string(ms) + "-" + std::to_string(sequence++) + ".tmp";
    return out;
}

void write_new_file(const std::filesystem::path& path, const void* data, std::size_t size, const std::string& what) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) throw std::runtime_error("Cannot create " + what);
    const char* failed = nullptr;
    const auto* bytes = static_cast<const char*>(data);
    while (size > 0 && !failed) {
        const ssize_t n = ::write(fd, bytes, std::min<std::size_t>(size, 1u << 30));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            failed = "Cannot write ";
            break;
        }
        bytes += n;
        size -= static_cast<std::size_t>(n);
    }
    if (!failed && ::fsync(fd) != 0) failed = "Cannot flush ";
    ::close(fd);
    if (!failed) return;
    ::unlink(path.c_str());
    throw std::runtime_error(failed + what);
}

bool listed_before(const std::string& a, const std::string& b) {
    const auto upper = [](char c) { return static_cast<unsigned char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c); };
    const auto less = [&](char x, char y) { return upper(x) < upper(y); };
    if (std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), less)) return true;
    return !std::lexicographical_compare(b.begin(), b.end(), a.begin(), a.end(), less) && a < b;
}

bool move_no_replace(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) != 0) {
        if (errno != EINVAL && errno != ENOSYS) return false;
        // This file system cannot refuse inside the rename. link() refuses for a file; a folder, and a file where there
        // are no hard links either, get a check just before the rename.
        std::error_code ec;
        if (!std::filesystem::is_directory(from, ec) && ::link(from.c_str(), to.c_str()) == 0) ::unlink(from.c_str());
        else if (std::filesystem::exists(std::filesystem::symlink_status(to, ec)) || ::rename(from.c_str(), to.c_str()) != 0) return false;
    }
    flush_folder(to.parent_path());
    return true;
}

namespace {

[[noreturn]] void throw_errno(const std::string& what) { throw std::system_error(errno, std::generic_category(), what); }

// Between fork and exec: system calls only. A sandbox may refuse close_range.
void close_from(int first) {
    if (::close_range(first, ~0u, 0) == 0) return;
    rlimit files{};
    ::getrlimit(RLIMIT_NOFILE, &files);
    for (rlim_t fd = static_cast<rlim_t>(first); fd < files.rlim_cur; ++fd) ::close(static_cast<int>(fd));
}

} // namespace

void Descriptor::reset(int fd) {
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
}

void Pipe::open() {
    int ends[2];
    if (::pipe2(ends, O_CLOEXEC) != 0) throw_errno("cannot create a pipe");
    read.reset(ends[0]);
    write.reset(ends[1]);
}

Descriptor lock_file(const std::filesystem::path& path, bool transient) {
    while (true) {
        Descriptor file(::open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644));
        if (!file) return file;
        if (::flock(file.get(), LOCK_EX | LOCK_NB) != 0) return Descriptor();
        // The last holder may have removed the file between our open and our lock: then the name is free again.
        struct stat opened {}, named {};
        if (!transient || (::fstat(file.get(), &opened) == 0 && ::lstat(path.c_str(), &named) == 0 &&
                           opened.st_dev == named.st_dev && opened.st_ino == named.st_ino))
            return file;
    }
}

void unlock_file(const std::filesystem::path& path, Descriptor& lock) {
    if (lock) ::unlink(path.c_str()); // before the close: until then nobody else takes the name
    lock.reset();
}

long write_quiet(int fd, const void* data, std::size_t size) {
    sigset_t pipe, before, pending;
    ::sigemptyset(&pipe);
    ::sigaddset(&pipe, SIGPIPE);
    ::sigpending(&pending);
    ::pthread_sigmask(SIG_BLOCK, &pipe, &before);
    const ssize_t written = ::write(fd, data, size);
    const int error = errno;
    if (written < 0 && error == EPIPE && ::sigismember(&pending, SIGPIPE) == 0) {
        const timespec now{};
        while (::sigtimedwait(&pipe, nullptr, &now) < 0 && errno == EINTR) {} // takes back the signal of this write
    }
    ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
    errno = error;
    return written;
}

bool move_replace(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (::rename(from.c_str(), to.c_str()) != 0) return false;
    flush_folder(to.parent_path());
    return true;
}

// The program waits, before its exec, for one byte on `go`, as a process created suspended. Meanwhile its guard starts: a
// copy of this process that only waits for `alive` to close, which the kernel does when we die, and then kills the group.
Process::Process(const Launch& launch) {
    // Everything the program needs is built here: between fork and exec it may only make system calls.
    std::vector<char*> argv;
    for (const std::string& a : launch.argv) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    const std::string added = launch.variable + "=" + launch.value, hidden = launch.hidden + "=";
    std::vector<char*> env;
    for (char** e = environ; *e; ++e) {
        if (!launch.variable.empty() && std::strncmp(*e, added.c_str(), launch.variable.size() + 1) == 0) continue;
        if (!launch.hidden.empty() && std::strncmp(*e, hidden.c_str(), hidden.size()) == 0) continue;
        env.push_back(*e);
    }
    if (!launch.variable.empty()) env.push_back(const_cast<char*>(added.c_str()));
    env.push_back(nullptr);

    Descriptor null;
    null.reset(::open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null.get() < 0) throw_errno("cannot open /dev/null");
    const int in = launch.in >= 0 ? launch.in : null.get(), out = launch.out >= 0 ? launch.out : null.get(),
              err = launch.err >= 0 ? launch.err : null.get();
    Pipe go, failure, alive;
    go.open();
    failure.open();
    alive.open();

    // A launcher may leave SIGCHLD ignored; the kernel would then reap the program itself and lose its exit code.
    struct sigaction child_signal {};
    if (::sigaction(SIGCHLD, nullptr, &child_signal) == 0 && child_signal.sa_handler == SIG_IGN) ::signal(SIGCHLD, SIG_DFL);

    // On a throw the destructor does not run: `pending` stops what already started.
    Process pending;
    pending.program_ = ::fork();
    if (pending.program_ < 0) throw_errno("cannot create a process");
    if (pending.program_ == 0) {
        ::setpgid(0, 0);
        ::close(go.write.get());
        char byte;
        ssize_t n;
        while ((n = ::read(go.read.get(), &byte, 1)) < 0 && errno == EINTR) {}
        if (n != 1) ::_exit(127);
        bool ready = ::dup2(in, STDIN_FILENO) >= 0 && ::dup2(out, STDOUT_FILENO) >= 0 && ::dup2(err, STDERR_FILENO) >= 0 &&
                     (launch.cwd.empty() || ::chdir(launch.cwd.c_str()) == 0);
        if (ready && launch.memory_limit != 0) {
            const rlimit data{launch.memory_limit, launch.memory_limit}, stack{1u << 20, 1u << 20}, core{0, 0};
            ready = ::setrlimit(RLIMIT_DATA, &data) == 0 && ::setrlimit(RLIMIT_STACK, &stack) == 0 && ::setrlimit(RLIMIT_CORE, &core) == 0;
        }
        if (ready) {
            ::signal(SIGPIPE, SIG_DFL);                  // a server ignores it, and exec would pass that on
            ::close_range(3, ~0u, CLOSE_RANGE_CLOEXEC); // also what other libraries opened without the flag
            ::execvpe(argv[0], argv.data(), env.data());
        }
        const int error = errno;
        [[maybe_unused]] const ssize_t told = ::write(failure.write.get(), &error, sizeof error);
        ::_exit(127);
    }
    ::setpgid(pending.program_, pending.program_); // here too: whichever of the two runs first
    pending.guard_ = ::fork();
    if (pending.guard_ < 0) throw_errno("cannot create a process");
    if (pending.guard_ == 0) {
        sigset_t all; // a signal sent to every process of our name must not end the guard with us
        ::sigfillset(&all);
        ::sigprocmask(SIG_SETMASK, &all, nullptr);
        ::prctl(PR_SET_NAME, "child guard");
        ::setpgid(0, 0); // a Ctrl-C ends our group, not the guard
        ::dup2(alive.read.get(), STDIN_FILENO);
        close_from(1);
        char byte;
        while (::read(STDIN_FILENO, &byte, 1) < 0 && errno == EINTR) {}
        ::kill(-pending.program_, SIGKILL);
        ::_exit(0);
    }
    ::setpgid(pending.guard_, pending.guard_);
    pending.alive_ = alive.write.release();
    pending.ended_ = static_cast<int>(::syscall(SYS_pidfd_open, pending.program_, 0));
    if (pending.ended_ < 0) throw_errno("cannot watch the process");
    failure.write.reset();
    if (::write(go.write.get(), "g", 1) != 1) throw_errno("cannot start the process");

    int error = 0; // the pipe closes empty when exec succeeds
    ssize_t told;
    while ((told = ::read(failure.read.get(), &error, sizeof error)) < 0 && errno == EINTR) {}
    if (told == sizeof error) throw StartError(error, std::generic_category(), "cannot start " + launch.argv.front());
    swap(pending);
}

bool Process::wait(std::chrono::milliseconds limit) const {
    pollfd event{ended_, POLLIN, 0};
    const auto until = std::chrono::steady_clock::now() + limit;
    while (true) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
        const int ready = ::poll(&event, 1, static_cast<int>(std::clamp<long long>(left, 0, 1 << 30)));
        if (ready > 0) return true;
        if (ready == 0 || errno != EINTR) return false;
    }
}

int Process::end() {
    const std::optional<int> status = stop();
    if (!status) throw std::system_error(ECHILD, std::generic_category(), "the exit code of the process was lost");
    return WIFEXITED(*status) ? WEXITSTATUS(*status) : -WTERMSIG(*status);
}

// The program is still unreaped at the kill, so its number cannot have passed to another group.
std::optional<int> Process::stop() {
    std::optional<int> result;
    if (program_ > 0) {
        ::kill(-program_, SIGKILL);
        int status = 0;
        pid_t reaped;
        while ((reaped = ::waitpid(program_, &status, 0)) < 0 && errno == EINTR) {}
        if (reaped == program_) result = status;
    }
    if (guard_ > 0) {
        ::kill(guard_, SIGKILL);
        while (::waitpid(guard_, nullptr, 0) < 0 && errno == EINTR) {}
    }
    if (ended_ >= 0) ::close(ended_);
    if (alive_ >= 0) ::close(alive_);
    program_ = guard_ = ended_ = alive_ = -1;
    return result;
}

Outcome run(const Command& command) {
    const auto started = std::chrono::steady_clock::now();
    // In a group of its own the program is in the background of our terminal, where the kernel stops whoever reads it.
    const bool no_input = !command.input && ::isatty(STDIN_FILENO) == 1;
    Pipe out, err;
    Descriptor input, log;
    if (command.input) { // in memory and not a pipe: no thread has to feed it, and a program that ignores it cannot stop us
        input.reset(::memfd_create("uzasset-stdin", MFD_CLOEXEC));
        if (input.get() < 0) throw_errno("cannot create the standard input");
        for (std::size_t at = 0; at < command.input->size();) {
            const ssize_t n = ::write(input.get(), command.input->data() + at, command.input->size() - at);
            if (n < 0 && errno != EINTR) throw_errno("cannot write the standard input");
            if (n > 0) at += static_cast<std::size_t>(n);
        }
        ::lseek(input.get(), 0, SEEK_SET);
    }
    if (!command.log.empty()) {
        log.reset(::open(command.log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
        if (log.get() < 0) throw_errno("cannot open " + command.log.string());
    } else {
        out.open();
        if (command.split_stderr) err.open();
    }
    Launch launch;
    launch.argv = command.argv;
    launch.cwd = command.cwd;
    launch.variable = command.variable;
    launch.value = command.value;
    launch.in = command.input ? input.get() : (no_input ? -1 : STDIN_FILENO);
    launch.out = log.get() >= 0 ? log.get() : out.write.get();
    launch.err = err.write.get() >= 0 ? err.write.get() : launch.out;
    Process process(launch);
    out.write.reset();
    err.write.reset();

    Outcome outcome;
    std::array<pollfd, 3> events{{{out.read.get(), POLLIN, 0}, {err.read.get(), POLLIN, 0}, {process.ended(), POLLIN, 0}}};
    // Waits up to `ms` and takes what there is; false when nothing came.
    const auto pump = [&](int ms) {
        const int ready = ::poll(events.data(), events.size(), ms);
        if (ready < 0 && errno == EINTR) return true;
        if (ready <= 0) return false;
        std::array<char, 65536> buffer;
        for (std::size_t i = 0; i < 2; ++i) {
            if (events[i].fd < 0 || events[i].revents == 0) continue;
            const ssize_t n = ::read(events[i].fd, buffer.data(), buffer.size());
            if (n > 0) (i == 0 ? outcome.out : outcome.err).append(buffer.data(), static_cast<std::size_t>(n));
            else if (n == 0 || errno != EINTR) events[i].fd = -1;
        }
        if (events[2].fd >= 0 && events[2].revents != 0) events[2].fd = -1;
        return true;
    };
    const auto deadline = started + command.timeout;
    while (events[2].fd >= 0) { // not until the pipes close: what the program left behind may hold them
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) break;
        pump(static_cast<int>(std::min<long long>(left, 1 << 30)));
    }
    outcome.timed_out = events[2].fd >= 0;
    outcome.exit_code = process.end();
    events[2].fd = -1;
    while ((events[0].fd >= 0 || events[1].fd >= 0) && pump(0)) {} // what was still in the pipes
    outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return outcome;
}

} // namespace uzasset::posix

#endif
