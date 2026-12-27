#pragma once

#ifndef _WIN32

// What the Windows branches of the toolbox ask of BCrypt and the Win32 file calls, for the POSIX branches beside them.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace uzasset::posix {

// Incremental SHA-256 (FIPS 180-4), with the processor's SHA instructions when it has them.
class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t size);
    std::string hex(); // lower case; ends the hash

private:
    void block(const std::uint8_t* bytes);

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_{};
    std::uint64_t length_{};
};

void random_bytes(void* out, std::size_t size);

// A name beside `target` that no other process and no other call uses: <target>.uzasset-<pid>-<ms>-<n>.tmp
std::filesystem::path staging_path(const std::filesystem::path& target);

// Creates `path`, which must not exist, writes and flushes it (CREATE_NEW, WriteFile, FlushFileBuffers). `what` names
// the file in the error; a file that could not be written whole is removed.
void write_new_file(const std::filesystem::path& path, const void* data, std::size_t size, const std::string& what);

// Renames a file or folder and flushes the rename. False when `to` exists (MoveFileEx without REPLACE_EXISTING).
bool move_no_replace(const std::filesystem::path& from, const std::filesystem::path& to);

// Renames a file over another and flushes the rename (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH).
bool move_replace(const std::filesystem::path& from, const std::filesystem::path& to);

// The order in which NTFS lists the names of a folder (upper case, ASCII letters only here); Linux lists them in none.
bool listed_before(const std::string& a, const std::string& b);

// Owns one file descriptor.
class Descriptor {
public:
    Descriptor() = default;
    explicit Descriptor(int fd) : fd_(fd) {}
    Descriptor(Descriptor&& other) noexcept : fd_(other.release()) {}
    Descriptor& operator=(Descriptor&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }
    ~Descriptor() { reset(); }
    void reset(int fd = -1);
    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
    explicit operator bool() const { return fd_ >= 0; }

private:
    int fd_{-1};
};

struct Pipe {
    Descriptor read, write;
    void open();
};

// Opens (creating it) and locks `path` against every other caller; empty, with errno EWOULDBLOCK, while one holds it.
// `transient`: the file is there only while it is held, as with FILE_FLAG_DELETE_ON_CLOSE; end it with unlock_file().
Descriptor lock_file(const std::filesystem::path& path, bool transient = false);
void unlock_file(const std::filesystem::path& path, Descriptor& lock);

// write() to a pipe whose reader may be gone: EPIPE without the signal that would end this process.
long write_quiet(int fd, const void* data, std::size_t size);

struct Launch {
    std::vector<std::string> argv;   // argv[0] without a slash is looked up in PATH
    std::filesystem::path cwd;       // empty: ours
    std::string variable, value;     // one environment variable over ours; none when `variable` is empty
    std::string hidden;              // one variable of ours that the program does not get
    int in{-1}, out{-1}, err{-1};    // its standard streams; -1: /dev/null. It inherits no other descriptor.
    std::uint64_t memory_limit{};    // bytes of private memory, and 1 MiB stacks as on Windows; 0: our limits
};

// The program itself could not start; code() says why. Other failures are plain std::system_error.
struct StartError : std::system_error {
    using std::system_error::system_error;
};

// One program and what it starts, as CreateProcess inside a kill-on-close job object: the whole process group is killed
// by end(), by the destructor, and when this process dies in any way. A child that leaves the group escapes.
class Process {
public:
    Process() = default;
    explicit Process(const Launch& launch);
    Process(Process&& other) noexcept { swap(other); }
    Process& operator=(Process&& other) noexcept {
        Process taken(std::move(other));
        swap(taken);
        return *this;
    }
    ~Process() { stop(); }
    explicit operator bool() const { return program_ > 0; }
    int id() const { return program_; }
    int ended() const { return ended_; }              // a descriptor that polls readable once the program has ended
    bool wait(std::chrono::milliseconds limit) const; // whether the program has ended
    // Kills whatever still runs of the group. The exit code of the program; negative: the signal that ended it.
    int end();

private:
    std::optional<int> stop();
    void swap(Process& other) noexcept {
        std::swap(program_, other.program_);
        std::swap(guard_, other.guard_);
        std::swap(ended_, other.ended_);
        std::swap(alive_, other.alive_);
    }
    int program_{-1}, guard_{-1}, ended_{-1}, alive_{-1};
};

// What a worker whose memory_limit is reached exits with; the job object tells its owner by a message instead.
constexpr int kMemoryLimitExit = 12;

// A program run to its end or to the timeout.
struct Command {
    std::vector<std::string> argv;
    std::filesystem::path cwd;
    std::string variable, value;
    std::filesystem::path log;        // receives stdout and stderr; empty: they are captured
    std::optional<std::string> input; // the whole standard input; none: the program reads ours
    bool split_stderr{};              // capture stderr in `err`, apart from `out`
    std::chrono::milliseconds timeout{};
};
struct Outcome {
    int exit_code{}; // as Process::end()
    bool timed_out{};
    std::string out, err;
    double seconds{};
};
Outcome run(const Command& command);

} // namespace uzasset::posix

#endif
