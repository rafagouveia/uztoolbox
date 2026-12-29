// The window of the packages, without a window and on the software renderer: a small model made here leaves one folder through the buttons and comes into another.
//     package_window_tests FOLDER [--card]
//     package_window_tests FOLDER --real ROOT ID INTO     a real model through the same functions, with pictures of every step in FOLDER; INTO: a root to import into
#include "app.hpp"
#include "picture.hpp"
#include <imgui_internal.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <random>
#include <sstream>

using namespace catalog;
using nlohmann::json;
namespace fs = std::filesystem;
using At = PackageDesk::Step;

namespace {
int failures = 0;
#define CHECK(what) do { if (!(what)) { ++failures; std::printf("%s(%d): %s\n", "package_window_tests.cpp", __LINE__, #what); } } while (false)

const std::string kId = "Creatures/Test/Little Beast";
std::string read_all(const fs::path& p) { std::ifstream in(p, std::ios::binary); std::ostringstream s; s << in.rdbuf(); return s.str(); }
void write(const fs::path& p, const std::string& s) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << s; }
std::string noise(std::size_t n, unsigned seed) { std::mt19937 r(seed); std::string s(n, '\0'); for (auto& c : s) c = static_cast<char>(r()); return s; }
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

json entry() {
    const json model = {{"piece", "00-Body"}, {"name", "Whole creature"}, {"label", ""}, {"glb", json()}, {"key", ""}, {"time", 100}, {"stats", {{"triangles", 12}, {"clips", 0}}}, {"textures", json::array()}};
    return {{"id", kId}, {"name", "Little Beast"}, {"family", "Test"}, {"section", "creatures"}, {"time", 50}, {"models", json::array({model})}};
}
std::string index_of(const json& entries) { return json{{"format", "uz.catalog/1"}, {"entries", entries}, {"problems", json::array()}}.dump(); }

// Stands in for the real one, which has its own tests: hands out what lies ready beside it.
constexpr const char* kChoose = R"(import json, pathlib, shutil, sys, time
here = pathlib.Path(__file__).parent
out = pathlib.Path(sys.argv[sys.argv.index('--out') + 1])
answer = json.loads((here / 'answer.json').read_text('utf-8'))
time.sleep(answer.get('wait', 0))
if 'say' in answer:
    sys.exit(answer['say'])
shutil.copyfile(here / 'files.json', out)
pathlib.Path(sys.argv[sys.argv.index('--result') + 1]).write_text(json.dumps(answer), 'utf-8')
sys.exit(3 if answer['stops'] else 0)
)";

struct Workshop {
    fs::path root;
    json answer;
    explicit Workshop(const fs::path& at, std::size_t large) : root(at) {
        const auto home = root / kId;
        write(home / "Final/SKM.fbx", noise(200000, 1));
        write(home / "Docs/notes.md", "The beast has four legs and a tail.\n");
        write(home / "Project/paint.bin", noise(large, 2));
        write(root / "Pipeline/panel/cache/catalog.json", index_of(json::array({entry()})));
        write(root / "Pipeline/package/choose.py", kChoose);
        json list = {{"root", root.string()}, {"id", kId}, {"name", "Little Beast"}, {"date", "2026-12-28"}, {"preview", ""}, {"entry", entry()}, {"files", json::array()}};
        std::uint64_t bytes = 0;
        for (const auto* f : {"Final/SKM.fbx", "Docs/notes.md", "Project/paint.bin"}) {
            list["files"].push_back({{"path", kId + "/" + f}});
            bytes += fs::file_size(home / f);
        }
        write(root / "Pipeline/package/files.json", list.dump());
        answer = {{"files", 3}, {"bytes", bytes}, {"others", {{"files", 2}, {"names", {"Imp", "Lasher"}}}}, {"left", {"Docs/a.md"}}, {"stops", json::array()}};
        say(answer);
    }
    void say(const json& a) const { write(root / "Pipeline/package/answer.json", a.dump()); }
};

struct Hand {
    App& app;
    gpu::Ref<gpu::Texture> screen;
    gpu::Ref<gpu::View> target;
    static constexpr int kWide = 1600, kHigh = 900;
    explicit Hand(App& a) : app(a) {
        screen = app.renderer().device()->texture({.width = kWide, .height = kHigh, .usage = gpu::Usage::RenderTarget});
        target = app.renderer().device()->view(screen, gpu::Usage::RenderTarget);
    }
    void frame() { app.poll(); app.draw_frame(target, kWide, kHigh, 1 / 60.f); }
    bool until(const std::function<bool()>& there, double seconds = 60) {
        for (const auto from = now(); now() - from < seconds; Sleep(2)) {
            frame();
            if (there()) return frame(), frame(), true;
        }
        return false;
    }
    bool until(At step, double seconds = 60) { return until([&] { return app.packages().step() == step; }, seconds); }
    ImGuiWindow* window(const char* part) const {
        for (auto* w : GImGui->Windows) if (w->WasActive && std::strstr(w->Name, part)) return w;
        return nullptr;
    }
    void press(const char* window_part, const char* label) {   // as by the keyboard: the button has to be there, in sight and not grey
        frame(); frame();
        auto* w = window(window_part);
        CHECK(w != nullptr);
        if (!w) { std::printf("     no window for %s: step %d, open %d, why %s\n", label, static_cast<int>(app.packages().step()), app.package_open(), app.packages().why().c_str()); return; }
        ImGui::ActivateItemByID(w->GetID(label));
        frame(); frame(); frame();
    }
    void click(float x, float y) {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y); frame(); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
    }
    void key(ImGuiKey k) { ImGui::GetIO().AddKeyEvent(k, true); frame(); ImGui::GetIO().AddKeyEvent(k, false); frame(); }
    void picture(const fs::path& file) { frame(); write_png(file, app.renderer().read_back(screen)); }
};

bool in_list(const App& app, const std::string& id) {
    const auto& all = app.library().entries;
    return std::any_of(all.begin(), all.end(), [&](const Entry& e) { return e.id == id; });
}
std::size_t files_in(const fs::path& p) { std::size_t n = 0; for (const auto& e : fs::directory_iterator(p)) n += e.is_regular_file(); return n; }

void test_export(const Workshop& studio, const fs::path& work, const fs::path& file) {
    App app(studio.root, nullptr, 1);
    app.read_index();
    app.open(kId);
    Hand hand(app);
    hand.until([&] { return app.settled(); });
    auto& desk = app.packages();

    auto* data = hand.window("data");
    CHECK(data != nullptr);
    hand.press("data", "Export package");
    CHECK(app.package_open());
    CHECK(hand.until(At::Ready));
    CHECK(desk.found().files == 3 && desk.found().others == 2 && desk.found().names.size() == 2 && desk.found().left == 1);
    hand.picture(work / "export-ready.png");
    const auto id = app.open_id();
    hand.click(150, 200);   // on the list, which lies behind it
    CHECK(app.open_id() == id && app.package_open());

    // Packing: the pictures go on.
    CHECK(desk.pack_to(file));
    std::vector<double> took;
    while (desk.step() == At::Packing && took.size() < 100000) {
        const auto from = now();
        hand.frame();
        took.push_back(now() - from);
        if (took.size() == 5) hand.picture(work / "export-packing.png");
        Sleep(1);
    }
    CHECK(desk.step() == At::Packed && fs::exists(file) && desk.packed().files == 3);
    std::sort(took.begin(), took.end());
    if (!took.empty()) std::printf("     pictures while packing: %zu, middle %.1f ms, longest %.1f ms\n", took.size(), took[took.size() / 2] * 1000, took.back() * 1000);
    CHECK(took.size() > 3 && took.back() < 2);
    std::printf("     %s\n", desk.file().string().c_str());
    hand.picture(work / "export-packed.png");
    hand.key(ImGuiKey_Escape);
    CHECK(!app.package_open() && desk.step() == At::Closed && !fs::exists(studio.root / "Pipeline/panel/cache/package"));

    // What must not leave stops it, in words, and nothing is written.
    auto stopped = studio.answer;
    stopped["stops"] = json::array({{{"kind", "keys"}, {"what", "A key or a password is written in it"}, {"count", 1}, {"files", {kId + "/Docs/notes.md"}}}});
    studio.say(stopped);
    app.export_package();
    CHECK(hand.until(At::Stopped));
    CHECK(desk.found().stops.size() == 1 && !desk.pack_to(work / "never.uzpack") && !fs::exists(work / "never.uzpack"));
    hand.picture(work / "export-stopped.png");
    hand.press("/block_", "close");
    CHECK(!app.package_open());

    studio.say(json::object({{"say", "This model has no folder."}}));
    app.export_package();
    CHECK(hand.until(At::Failed));
    std::printf("     %s\n", desk.why().c_str());
    CHECK(desk.why() == "The files could not be checked: This model has no folder.");
    hand.press("/block_", "close");

    // Stopped by hand: while the files are chosen, and while they are packed.
    auto slow = studio.answer;
    slow["wait"] = 30;
    studio.say(slow);
    app.export_package();
    hand.frame();
    auto from = now();
    hand.press("/block_", "cancel");
    CHECK(desk.step() == At::Failed && desk.why() == "Stopped. No package was written." && now() - from < 5);
    hand.press("/block_", "close");
    studio.say(studio.answer);
    {   // a big file more, so that it is still at work when it is stopped
        auto list = json::parse(read_all(studio.root / "Pipeline/package/files.json"));
        write(studio.root / kId / "Project/big.bin", "");
        fs::resize_file(studio.root / kId / "Project/big.bin", 4'000'000'000);
        list["files"].push_back({{"path", kId + "/Project/big.bin"}});
        write(studio.root / "Pipeline/package/files.json", list.dump());
    }
    app.export_package();
    CHECK(hand.until(At::Ready));
    fs::create_directories(work / "stopped");
    CHECK(desk.pack_to(work / "stopped/half.uzpack"));
    hand.frame();
    hand.press("/block_", "go on beside");   // it goes on, and the bar at the foot shows it
    CHECK(!app.package_open() && desk.busy());
    hand.picture(work / "export-beside.png");
    app.import_package();                     // the same window: one work at a time
    CHECK(app.package_open());
    from = now();
    hand.press("/block_", "cancel");
    CHECK(hand.until(At::Failed));
    std::printf("     stopped after %.2f s\n", now() - from);
    CHECK(desk.why() == "Stopped. No package was written." && now() - from < 5 && files_in(work / "stopped") == 0);
}

void test_import(const Workshop& studio, const fs::path& work, const fs::path& file) {
    const auto to = work / "to";
    write(to / "Pipeline/panel/cache/catalog.json", index_of(json::array()));
    App app(to, nullptr, 1);
    app.read_index();
    Hand hand(app);
    hand.until([&] { return app.settled(); });
    auto& desk = app.packages();
    CHECK(!in_list(app, kId));

    CHECK(desk.begin_import(file));
    CHECK(hand.until(At::Imported));
    CHECK(app.package_open());   // it came by itself
    CHECK(desk.imported().written == 3 && hand.until([&] { return in_list(app, kId); }, 10));   // without a restart
    for (const auto* f : {"Final/SKM.fbx", "Docs/notes.md", "Project/paint.bin"}) CHECK(read_all(studio.root / kId / f) == read_all(to / kId / f));
    hand.picture(work / "import-done.png");
    hand.press("/block_", "show the model");
    CHECK(!app.package_open() && app.open_id().starts_with(kId));

    // Files of its own: nothing is written before the choice.
    const auto mine = to / kId / "Docs/notes.md";
    write(mine, "My own words.\n");
    fs::remove(to / kId / "Final/SKM.fbx");
    CHECK(desk.begin_import(file));
    CHECK(hand.until(At::Differs));
    CHECK(desk.imported().differing.size() == 1 && !fs::exists(to / kId / "Final/SKM.fbx"));
    hand.picture(work / "import-differs.png");
    hand.press("/block_", "keep mine");
    CHECK(hand.until(At::Imported));
    CHECK(read_all(mine) == "My own words.\n" && fs::exists(to / kId / "Final/SKM.fbx"));
    hand.press("/block_", "close");
    CHECK(desk.begin_import(file));
    CHECK(hand.until(At::Differs));
    hand.press("/block_", "replace");
    CHECK(hand.until(At::Imported));
    CHECK(read_all(mine) == read_all(studio.root / kId / "Docs/notes.md"));
    bool kept = false;
    for (const auto& e : fs::recursive_directory_iterator(to / kId / "Temp/before-import")) kept |= e.is_regular_file() && read_all(e.path()) == "My own words.\n";
    CHECK(kept);
    hand.press("/block_", "close");

    // What is no package, one that ends too early, and one that is not there.
    write(work / "no.uzpack", "not a package");
    auto half = read_all(file);
    half.resize(half.size() / 2);
    write(work / "half.uzpack", half);
    for (const auto* bad : {"no.uzpack", "half.uzpack", "gone.uzpack"}) {
        CHECK(desk.begin_import(work / bad));
        CHECK(hand.until(At::Failed));
        std::printf("     %s: %s\n", bad, desk.why().c_str());
        CHECK(!desk.why().empty());
        hand.press("/block_", "close");
    }

    // A folder that only holds imported models has nothing to choose the files with.
    app.open(kId);
    app.export_package();
    hand.frame();
    hand.picture(work / "import-failed.png");
    CHECK(desk.step() == At::Failed && desk.why().starts_with("This folder only holds imported models."));
}

void real(const fs::path& work, const fs::path& root, const std::string& id, const fs::path& into) {
    const auto file = work / "real.uzpack";
    {
        App app(root, nullptr, 1);
        app.read_index();
        app.open(id);
        Hand hand(app);
        hand.until([&] { return app.settled(); }, 200);
        hand.press("data", "Export package");
        CHECK(hand.until([&] { return !app.packages().busy(); }, 200));
        hand.picture(work / "real-export.png");
        CHECK(app.packages().step() == At::Ready);
        if (failures) return;
        CHECK(app.packages().pack_to(file));
        std::vector<double> took;
        for (bool shown = false; app.packages().step() == At::Packing; Sleep(4)) {
            const auto from = now();
            hand.frame();
            took.push_back(now() - from);
            if (!shown && app.packages().told().what == "packing" && app.packages().told().done) shown = true, hand.picture(work / "real-packing.png");
        }
        std::sort(took.begin(), took.end());
        std::printf("packed: %s %.0f s, %llu -> %llu bytes; %zu pictures, middle %.1f ms, 99 of 100 below %.1f ms, longest %.1f ms\n", app.packages().why().c_str(), app.packages().seconds(),
                    static_cast<unsigned long long>(app.packages().packed().bytes), static_cast<unsigned long long>(app.packages().packed().size), took.size(), took[took.size() / 2] * 1000, took[took.size() * 99 / 100] * 1000, took.back() * 1000);
        CHECK(app.packages().step() == At::Packed);
        hand.picture(work / "real-packed.png");
        if (failures) return;
    }
    App app(into, nullptr, 1);
    app.read_index();
    Hand hand(app);
    CHECK(app.packages().begin_import(file));
    CHECK(hand.until([&] { return !app.packages().busy(); }, 1000));
    hand.picture(work / "real-import.png");
    std::printf("imported: %s %llu files, %llu were here, %zu differ, %.0f s\n", app.packages().why().c_str(), static_cast<unsigned long long>(app.packages().imported().written), static_cast<unsigned long long>(app.packages().imported().same),
                app.packages().imported().differing.size(), app.packages().seconds());
    CHECK(app.packages().step() == At::Imported && hand.until([&] { return in_list(app, id); }, 30));
    hand.press("/block_", "show the model");
    hand.until([&] { return app.settled(); }, 200);
    hand.picture(work / "real-shown.png");
}
}  // namespace

int main(int count, char** list) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (count < 2) { std::printf("usage: package_window_tests FOLDER [--card] | FOLDER --real ROOT ID INTO\n"); return 2; }
    const auto work = fs::absolute(list[1]);
    try {
        if (count == 6 && !std::strcmp(list[2], "--real")) {
            fs::create_directories(work);
            real(work, fs::absolute(list[3]), list[4], fs::absolute(list[5]));
            std::printf("%s real\n", failures ? "FAIL" : "ok  ");
            return failures ? 1 : 0;
        }
        Renderer::wanted.software = count < 3 || std::strcmp(list[2], "--card");
        fs::remove_all(work);
        fs::create_directories(work);
        const Workshop studio(work / "from", 60'000'000);
        const auto file = work / "beast.uzpack";
        for (const auto& [name, run] : {std::pair{"export", &test_export}, {"import", &test_import}}) {
            const int before = failures;
            run(studio, work, file);
            std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
        }
    } catch (const std::exception& e) { ++failures; std::printf("FAIL %s\n", e.what()); }
    return failures ? 1 : 0;
}
