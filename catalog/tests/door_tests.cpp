// The door between two catalogues: the second one of a user is heard, and nobody else is. Another user needs root: without it that part is left out.
#include "door_linux.hpp"

#include <sys/wait.h>

#include <functional>

namespace {

int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

constexpr uid_t kStranger = 65534;

int as(uid_t user, const std::function<int()>& run) {   // what it says, in a process of that user
    std::fflush(stdout);
    const pid_t child = fork();
    if (!child) _exit(user != geteuid() && setresuid(user, user, user) ? 99 : run());
    int state = 0;
    return child > 0 && waitpid(child, &state, 0) == child && WIFEXITED(state) ? WEXITSTATUS(state) : 98;
}

}  // namespace

int main() {
    using catalog::Door;
    setenv("XDG_ACTIVATION_TOKEN", "leave", 1);
    const auto name = "UzCatalogDoorTest-" + std::to_string(getpid());
    const auto knock = [&](const char* model) { return [&name, model] { Door d; return d.open(model, name) ? 1 : 0; }; };
    {
        Door first;
        CHECK(first.open("", name) && first.handle() >= 0);
        CHECK(!first.knocked());
        CHECK(as(geteuid(), knock("one")) == 0);
        const auto heard = first.knocked();
        CHECK(heard && heard->leave == "leave" && heard->model == "one");
        CHECK(as(geteuid(), knock("two")) == 0 && as(geteuid(), knock("/a folder/three.glb")) == 0);
        const auto last = first.knocked();   // the last one counts
        CHECK(last && last->model == "/a folder/three.glb");
        CHECK(!first.knocked());
        if (!geteuid()) {
            CHECK(as(kStranger, knock("stranger")) == 1);   // it gets a window of its own
            CHECK(!first.knocked());
            CHECK(as(kStranger, [&] {   // and one that does not look whom it talks to is not heard either
                sockaddr_un at{};
                at.sun_family = AF_UNIX;
                name.copy(at.sun_path + 1, sizeof at.sun_path - 1);
                const int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
                if (connect(s, reinterpret_cast<const sockaddr*>(&at), static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size()))) return 1;
                return send(s, "\0bad", 4, MSG_NOSIGNAL) == 4 ? 0 : 2;
            }) == 0);
            CHECK(!first.knocked());
        }
    }
    Door again;   // the name is free after the first one, without a file that stays
    CHECK(again.open("", name) && again.handle() >= 0);
    if (!geteuid()) {
        const auto taken = name + "-taken";
        int ready[2], done[2];
        if (pipe(ready) || pipe(done)) return 1;
        const pid_t thief = fork();
        if (!thief) {   // another user took the name first
            Door d;
            char c = setresuid(kStranger, kStranger, kStranger) || !d.open("", taken) ? 'n' : 'y';
            if (write(ready[1], &c, 1) != 1 || read(done[0], &c, 1) != 1) _exit(3);
            _exit(d.knocked() ? 1 : 0);
        }
        char c = 0;
        CHECK(read(ready[0], &c, 1) == 1 && c == 'y');
        Door own;
        CHECK(own.open("secret.glb", taken) && own.handle() < 0);   // opens all the same, and tells the thief nothing
        CHECK(write(done[1], &c, 1) == 1);
        int state = 0;
        CHECK(waitpid(thief, &state, 0) == thief && WIFEXITED(state) && !WEXITSTATUS(state));
    } else {
        std::printf("left: another user (needs root)\n");
    }
    std::printf("%s door\n", failures ? "FAIL" : "ok  ");
    return failures ? 1 : 0;
}
