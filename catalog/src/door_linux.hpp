// One catalogue is enough: the first one of a user listens at a name, and a second one only knocks there and says which model it was started for.
// The name is an abstract one, which has no file and no owner: so both sides ask the system who the other is, and only the same user counts.
#pragma once

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

namespace catalog {

class Door {
public:
    struct Knock { std::string leave, model; };   // the leave of the desktop to come to the front

    Door() = default;
    Door(const Door&) = delete;
    Door& operator=(const Door&) = delete;
    ~Door() { if (socket_ >= 0) close(socket_); }

    static std::string name_of(uid_t user) { return "UzCatalogWindow-" + std::to_string(user); }

    bool open(const std::string& model, const std::string& name = name_of(geteuid())) {   // false: another one of this user is at it, and knows now
        sockaddr_un at{};
        at.sun_family = AF_UNIX;
        const auto length = name.copy(at.sun_path + 1, sizeof at.sun_path - 1);   // a first 0: no file
        const auto size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + length);
        const auto* where = reinterpret_cast<const sockaddr*>(&at);
        socket_ = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (socket_ < 0) return true;
        if (!bind(socket_, where, size) && !listen(socket_, 8)) return true;
        close(socket_);
        socket_ = -1;   // whoever has the name: this one does not listen
        const int there = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (there < 0) return true;
        const char* leave = std::getenv("XDG_ACTIVATION_TOKEN");   // the desktop's, to come to the front: the one that was started now hands it on
        const std::string word = (leave ? leave : "") + std::string(1, 0) + model;
        const bool told = !connect(there, where, size) && same_user(there) && send(there, word.data(), word.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(word.size());
        close(there);
        return !told;   // the name of somebody else, or nobody who hears: a window of its own
    }

    std::optional<Knock> knocked() {
        std::optional<Knock> last;
        for (int guest; socket_ >= 0 && (guest = accept4(socket_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0; close(guest)) {
            if (!same_user(guest)) continue;
            char word[8192];
            pollfd ready{guest, POLLIN, 0};
            if (poll(&ready, 1, 200) <= 0) continue;   // it speaks at once after it came in
            const ssize_t n = recv(guest, word, sizeof word, 0);
            if (n <= 0) continue;
            const std::string all(word, static_cast<std::size_t>(n));
            const auto end = std::min(all.find('\0'), all.size());
            last = Knock{all.substr(0, end), all.substr(std::min(end + 1, all.size()))};
        }
        return last;
    }
    int handle() const { return socket_; }

private:
    static bool same_user(int other) {
        ucred who{};
        socklen_t size = sizeof who;
        return !getsockopt(other, SOL_SOCKET, SO_PEERCRED, &who, &size) && size == sizeof who && who.uid == geteuid();
    }
    int socket_ = -1;
};

}  // namespace catalog
