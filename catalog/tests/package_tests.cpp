// Packages (.uzpack): packed, checked and imported, whole, broken, hostile, and into a folder where something is already.
// Everything is written below the folder given on the command line; an UzPainter project may follow, to be taken apart as a real one.
#include "package.hpp"

#include <zstd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

using namespace catalog::package;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

int failures = 0;
#define CHECK(what) do { if (!(what)) { ++failures; std::printf("%s(%d): %s\n", "package_tests.cpp", __LINE__, #what); } } while (false)

const std::string kId = "Creatures/Test/Little Beast";
fs::path wide(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string read_all(const fs::path& p) { std::ifstream in(p, std::ios::binary); std::ostringstream s; s << in.rdbuf(); return s.str(); }
void write(const fs::path& p, const std::string& s) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << s; }
std::size_t files_in(const fs::path& p) { std::size_t n = 0; for (const auto& e : fs::recursive_directory_iterator(p)) n += e.is_regular_file(); return n; }
std::string error(const std::function<void()>& run) { try { run(); } catch (const std::exception& e) { return e.what(); } return ""; }   // "" when nothing went wrong
bool says(const std::string& all, const char* word) { return all.find(word) != all.npos; }

std::string noise(std::size_t n, unsigned seed) { std::mt19937 r(seed); std::string s(n, '\0'); for (auto& c : s) c = static_cast<char>(r()); return s; }
std::string wave(std::size_t n) { std::vector<float> v(n); for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<float>(i % 977) * 0.013f + static_cast<float>(i) * 1e-5f; return {reinterpret_cast<const char*>(v.data()), n * 4}; }
std::string frame(const std::string& s) {
    const auto c = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, 3);
    ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1);
    std::string out(ZSTD_compressBound(s.size()), '\0');
    out.resize(ZSTD_compress2(c, out.data(), out.size(), s.data(), s.size()));
    ZSTD_freeCCtx(c);
    return out;
}
void put(std::string& s, std::size_t at, std::uint64_t v, int n) { for (int i = n; i--; v >>= 8) s[at + i] = static_cast<char>(v); }

// A SQLite file with one table leaf on page 2, whose row holds a text and a blob that runs on over pages, as UzPainter keeps its pictures.
std::string project(const std::string& bytes) {
    const auto blob = frame(bytes);
    const auto varint = [](std::uint64_t v) { std::string s(1, static_cast<char>(v & 127)); while (v >>= 7) s.insert(s.begin(), static_cast<char>((v & 127) | 128)); return s; };
    std::string head = varint(13 + 2 * 3) + varint(blob.size() * 2 + 12);
    const auto row = varint(head.size() + 1) + head + "abc" + blob;
    const std::size_t page = 4096, most = page - 35, least = (page - 12) * 32 / 255 - 23, rest = least + (row.size() - least) % (page - 4), local = rest <= most ? rest : least;
    const auto cell = varint(row.size()) + varint(1) + row.substr(0, local);
    std::string out(2 * page, '\0');
    std::memcpy(out.data(), "SQLite format 3", 16);
    put(out, 16, page, 2);
    out[100] = 0x05;
    const auto at = page - cell.size() - 4;
    out[page] = 0x0D;
    put(out, page + 3, 1, 2);
    put(out, page + 8, at, 2);
    std::memcpy(out.data() + page + at, cell.data(), cell.size());
    std::vector<std::string> chain;   // from the last page of the file back to the first, as SQLite does where it uses free pages again
    for (std::size_t from = local; from < row.size(); from += page - 4) chain.push_back(std::string(4, '\0') + row.substr(from, page - 4));
    put(out, 2 * page - 4, 2 + chain.size(), 4);
    for (std::size_t i = chain.size(); i--; ) {
        chain[i].resize(page);
        if (i + 1 < chain.size()) put(chain[i], 0, 1 + chain.size() - i, 4);
        out += chain[i];
    }
    return out;
}

std::string glb(const std::string& image) {
    json j = {{"asset", {{"version", "2.0"}}}, {"buffers", {{{"byteLength", image.size() + 64}}}}, {"bufferViews", {{{"buffer", 0}, {"byteOffset", 64}, {"byteLength", image.size()}}}}, {"images", {{{"bufferView", 0}, {"mimeType", "image/png"}}}}};
    auto text = j.dump();
    while (text.size() % 4) text += ' ';
    const auto word = [](std::size_t v) { const auto n = static_cast<std::uint32_t>(v); return std::string(reinterpret_cast<const char*>(&n), 4); };
    const auto body = std::string(64, 'v') + image;
    return "glTF" + word(2) + word(28 + text.size() + body.size()) + word(text.size()) + "JSON" + text + word(body.size()) + std::string("BIN\0", 4) + body;
}

struct Made { fs::path root, file; json list; };

Made make(const fs::path& work) {
    Made m{work / "from", work / "beast.uzpack", {}};
    const auto picture = noise(300000, 1);
    const auto home = m.root / wide(kId);
    write(home / "Final/T_BaseColor.png", picture);
    write(home / "Project/again.png", picture);
    write(home / "Project/paint.uzp", project(picture));
    write(home / "Project/other.uzp", std::string("SQLite format 3\0", 16) + noise(9000, 5));   // not one
    write(home / "Final/SKM.glb", glb(picture));
    write(home / "Project/fields.npz", wave(400000));
    write(home / "Project/large.bin", wave(3000000));
    write(home / "Docs/empty.txt", "");
    write(home / L"Docs/a\u00e7\u00e3o.txt", "accents");
    for (int i = 0; i < 40; ++i) write(home / "Docs" / (std::to_string(i) + ".md"), "Note " + std::to_string(i) + ": the beast has four legs and a tail.\n");
    write(m.root / "Pipeline/panel/cache/glb/0a.glb", noise(5000, 9));
    fs::last_write_time(home / "Docs/1.md", fs::last_write_time(home / "Docs/1.md") - std::chrono::hours(1000));
    m.list = {{"root", m.root.string()}, {"id", kId}, {"name", "Little Beast"}, {"date", "2026-12-28"}, {"preview", kId + "/Final/T_BaseColor.png"}, {"entry", {{"id", kId}, {"group", "Test"}}}, {"files", json::array()}};
    for (const auto& e : fs::recursive_directory_iterator(m.root)) if (e.is_regular_file()) {
        const auto s = fs::relative(e.path(), m.root).generic_u8string();
        m.list["files"].push_back({{"path", std::string(s.begin(), s.end())}});
    }
    return m;
}

// In 100 ns, as a package keeps the time of a file: Linux counts finer.
auto ticks(const fs::path& p) { return std::chrono::floor<std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>>(fs::last_write_time(p).time_since_epoch()).count(); }

bool equal(const Made& m, const fs::path& to) {
    for (const auto& f : m.list["files"]) {
        const auto p = wide(f["path"]);
        if (!fs::exists(to / p) || read_all(m.root / p) != read_all(to / p) || ticks(m.root / p) != ticks(to / p)) { std::printf("differs: %s\n", f["path"].get<std::string>().c_str()); return false; }
    }
    return true;
}

fs::path fresh(const fs::path& p) { fs::remove_all(p); fs::create_directories(p); return p; }

void test_round(const Made& m, const fs::path& work, const Packed& said) {
    CHECK(said.files == m.list["files"].size() && said.same_files == 1 && said.made_files == 2 && said.whole == 0);
    CHECK(said.size == fs::file_size(m.file) && said.size < 300000 + 9000 + 5000 + 3400000 && said.size < said.bytes / 4);   // the picture lies in it once and not four times
    CHECK(files_in(work) == m.list["files"].size() + 1);   // nothing of ours is left
    check(m.file);
    CHECK(content(m.file, kId + "/Docs/3.md") == read_all(m.root / wide(kId) / "Docs/3.md"));
    CHECK(says(error([&] { content(m.file, "no/such"); }), "has no"));
    const auto to = fresh(work / "to");
    const auto done = unpack(m.file, to);
    CHECK(done.written == said.files && done.same == 0 && done.differing.empty() && done.listed);
    CHECK(equal(m, to));
    CHECK(files_in(to) == said.files + 1);   // the list of the catalogue
    const auto again = unpack(m.file, to);
    CHECK(again.written == 0 && again.same == said.files);
    const auto all = json::parse(read_all(to / "Pipeline/panel/cache/catalog.json"));
    CHECK(all["entries"].size() == 1 && all["entries"][0]["id"] == kId && all["groups"] == json{"Test"});
}

void test_differing(const Made& m, const fs::path& work) {
    const auto to = fresh(work / "other");
    const auto mine = to / wide(kId) / "Docs/3.md";
    write(mine, "my own note");
    write(to / "Pipeline/panel/cache/catalog.json", R"({"format":"uz.catalog/1","groups":["Farm"],"entries":[{"id":"Creatures/Farm/Cow"},{"id":"Creatures/Test/Little Beast","old":1}],"problems":[]})");
    auto done = unpack(m.file, to);
    CHECK(done.written == 0 && done.differing.size() == 1 && done.differing[0] == kId + "/Docs/3.md" && files_in(to) == 2);
    done = unpack(m.file, to, Differing::Keep);
    CHECK(done.written == m.list["files"].size() - 1 && read_all(mine) == "my own note" && !done.listed);
    done = unpack(m.file, to, Differing::Replace);
    CHECK(done.written == 1 && equal(m, to) && done.listed);
    CHECK(read_all(to / wide(kId) / "Temp/before-import" / wide(kId) / "Docs/3.md") == "my own note");
    const auto all = json::parse(read_all(to / "Pipeline/panel/cache/catalog.json"));
    CHECK(all["entries"].size() == 2 && !all["entries"][1].contains("old") && all["groups"].size() == 2);
}

void test_broken(const Made& m, const fs::path& work) {
    const auto good = read_all(m.file);
    const auto bad = work / "bad.uzpack";
    const auto refused = [&](const std::string& bytes, const char* word) {
        write(bad, bytes);
        const auto to = fresh(work / "bad-to");
        const auto why = error([&] { unpack(bad, to); }), checked = error([&] { check(bad); });
        const bool ok = says(why, word) && says(checked, word) && files_in(to) == 0 && fs::is_empty(to);
        if (!ok) std::printf("import: %s\ncheck: %s\n", why.c_str(), checked.c_str());
        return ok;
    };
    CHECK(refused(good.substr(0, good.size() / 2), "damaged or incomplete"));
    CHECK(refused(good.substr(0, good.size() - 1), "damaged or incomplete"));
    CHECK(refused(good + "x", "damaged or incomplete"));
    CHECK(refused(good.substr(0, 30), "is not a package"));
    CHECK(refused("", "is not a package"));
    CHECK(refused("PK\3\4" + good.substr(4), "is not a package"));
    auto s = good;
    s[8] = 9;
    CHECK(refused(s, "newer UzCatalog"));
    std::mt19937 r(3);
    for (int i = 0; i < 25; ++i) {   // one wrong bit, anywhere behind the start
        s = good;
        s[64 + r() % (s.size() - 64)] ^= static_cast<char>(1 << r() % 8);
        CHECK(refused(s, "damaged or incomplete"));
    }
}

void test_hostile(const Made& m, const fs::path& work) {
    const auto bad = work / "bad.uzpack";
    const auto head = read(m.file);
    std::uint64_t end = 64;
    for (const auto& b : head["blocks"]) end = std::max(end, b[0].get<std::uint64_t>() + b[1].get<std::uint64_t>());
    const auto refused = [&](const std::function<void(json&)>& change) {
        auto h = head;
        change(h);
        fs::copy_file(m.file, bad, fs::copy_options::overwrite_existing);
        seal(bad, end, h);
        const auto to = fresh(work / "in/bad-to");
        const auto why = error([&] { unpack(bad, to); });
        const bool ok = !why.empty() && files_in(work / "in") == 0;
        if (!ok) std::printf("not refused: %s\n", why.c_str());
        return ok;
    };
    for (const char* path : {"../out.txt", "Creatures/Test/Little Beast/../../../../out.txt", "/out.txt", "C:/out.txt", "C:out.txt", "//server/out.txt", "Creatures\\out.txt", "Creatures/Test/Little Beast/a:b", "Creatures/Test/Little Beast/..",
                             "Creatures/Test/Little Beast/con.txt", "Creatures/Test/Little Beast/NUL", "Creatures/Test/Little Beast/a. ", "Creatures/Test/Little Beast//a", "Creatures/Test/Little Beast/a\n",
                             "Pipeline/panel/portal.py", "Pipeline/panel/cache/glb/run.py", ".git/hooks/pre-commit", "Creatures/Test/Little Beast/.git/config", "Creatures/Test/Other Beast/a.txt", "CLAUDE.md", ""}) {
        const bool ok = refused([&](json& h) { h["files"][0]["path"] = path; });
        CHECK(ok);
        if (!ok) std::printf("  path %s\n", path);
    }
    CHECK(safe("a/b c.txt") && !safe("a/\xff") && !safe("a/CoM1.txt") && !safe("a/b."));
    CHECK(refused([](json& h) { h["id"] = "Pipeline/panel"; }));
    CHECK(refused([](json& h) { h["id"] = "Creatures"; }));
    CHECK(refused([](json& h) { h["entry"]["id"] = "Creatures/Test/Other Beast"; }));
    CHECK(refused([](json& h) { h["files"][1]["path"] = h["files"][0]["path"]; }));
    CHECK(refused([](json& h) { auto s = h["files"][0]["path"].get<std::string>(); s.back() = static_cast<char>(toupper(s.back())); s[0] = 'c'; h["files"][1]["path"] = s; }));
    CHECK(refused([](json& h) { h["files"][0]["sha256"] = std::string(64, '0'); }));
    CHECK(refused([](json& h) { h["files"][0]["size"] = 1ull << 60; }));
    CHECK(refused([](json& h) { h["files"][0].erase("time"); }));
    CHECK(refused([](json& h) { h["blocks"][0][0] = 1ull << 50; }));
    CHECK(refused([](json& h) { h["blocks"][0][1] = -1; }));
    CHECK(refused([](json& h) { h["blobs"][0][0] = 9999; }));
    CHECK(refused([](json& h) { h["blobs"][0][2] = -5; }));
    CHECK(refused([](json& h) { h["files"] = 3; }));
    for (auto& f : read(m.file)["files"]) if (f.contains("parts")) {
        const auto path = f["path"];
        const auto one = [&](json& h) -> json& { for (auto& g : h["files"]) if (g["path"] == path) return g; return h; };
        CHECK(refused([&](json& h) { one(h)["parts"] = json::array(); }));
        CHECK(refused([&](json& h) { one(h)["rest"] = 0; }));
        CHECK(refused([&](json& h) { one(h)["pieces"] = one(h)["rest"]; }));
    }
    // a folder on the way that leads somewhere else
    const auto to = fresh(work / "in/link-to"), away = fresh(work / "in/away");
    fs::create_directories(to / "Creatures");
    std::error_code made;
#ifdef _WIN32
    const auto line = L"cmd /c mklink /J \"" + (to / "Creatures\\Test").wstring() + L"\" \"" + away.wstring() + L"\" >nul";
    if (_wsystem(line.c_str())) made = std::make_error_code(std::errc::io_error);
#else
    fs::create_directory_symlink(away, to / "Creatures/Test", made);
#endif
    if (!made) {
        CHECK(says(error([&] { unpack(m.file, to); }), "is a link"));
        CHECK(fs::is_empty(away));
        fs::remove(to / "Creatures/Test");
    } else CHECK(!"the link could not be made");
}

// The same number stands for the same moment on every system: 2026-12-29 00:00:00 UTC.
void test_time(const Made& m, const fs::path& work) {
    constexpr std::int64_t kMoment = 134'429'760'000'000'000;
    const auto list = read(m.file)["files"];
    for (const auto& f : list) if (f["path"] == kId + "/Docs/1.md") {
        const auto now = std::chrono::duration_cast<std::chrono::hours>(std::chrono::system_clock::now().time_since_epoch()).count();
        const auto said = f["time"].get<std::int64_t>() / 36'000'000'000 - 3'234'576;   // hours since 1970
        CHECK(now - said >= 999 && now - said <= 1002);   // it was made 1000 hours old
    }
    std::uint64_t end = 64;
    const auto head = read(m.file);
    for (const auto& b : head["blocks"]) end = std::max(end, b[0].get<std::uint64_t>() + b[1].get<std::uint64_t>());
    const auto file = work / "time.uzpack", to = work / "time";
    const auto with = [&](std::int64_t time) {   // in with it and out again
        auto h = head;
        for (auto& f : h["files"]) f["time"] = time;
        fs::copy_file(m.file, file, fs::copy_options::overwrite_existing);
        seal(file, end, h);
        unpack(file, fresh(to));
        auto again = m.list;
        again["root"] = to.string();
        pack(again, file);
        return read(file)["files"][0]["time"].get<std::int64_t>();
    };
    CHECK(with(kMoment) == kMoment);
#ifndef _WIN32
    CHECK(with(INT64_MIN) > 0 && with(INT64_MAX) > kMoment);   // a time that no file here can have does no harm
#endif
    CHECK(with(kMoment + 1) == kMoment + 1);
}

void test_stop(const Made& m, const fs::path& work) {
    std::atomic<bool> stop = false;
    Job job;
    job.cancel = &stop;
    job.progress = [&](const char* what, std::uint64_t, std::uint64_t) { if (std::string(what) != "comparing" && std::string(what) != "reading") stop = true; };
    const auto to = fresh(work / "stopped");
    CHECK(error([&] { unpack(m.file, to, Differing::Stop, job); }) == "Stopped" && fs::is_empty(to));
    stop = false;
    CHECK(error([&] { pack(m.list, work / "stopped/x.uzpack", job); }) == "Stopped" && fs::is_empty(to));
    auto list = m.list;
    list["files"].push_back({{"path", kId + "/none.txt"}});
    CHECK(!error([&] { pack(list, work / "stopped/x.uzpack"); }).empty() && fs::is_empty(to));
    CHECK(!error([&] { unpack(m.file, work / "no such folder"); }).empty());
}

void test_real(const fs::path& project_file, const fs::path& work) {
    const auto root = fresh(work / "real");
    fs::create_directories(root / wide(kId));
    fs::copy_file(project_file, root / wide(kId) / "a.uzp");
    const json list = {{"root", root.string()}, {"id", kId}, {"name", "real"}, {"files", {{{"path", kId + "/a.uzp"}}}}};
    const auto said = pack(list, work / "real.uzpack");
    CHECK(said.made_files == 1 && said.whole == 0);
    check(work / "real.uzpack");
    std::printf("a real project: %.1f MB, packed %.1f MB\n", static_cast<double>(said.bytes) / 1e6, static_cast<double>(said.size) / 1e6);
}

}

#ifdef _WIN32
int wmain(int count, wchar_t** list) {
#else
int main(int count, char** list) {
#endif
    if (count < 2) return 2;
    const fs::path work = fs::absolute(list[1]) / "package-tests";
    try {
        fresh(work);
        const auto m = make(fresh(work / "a"));
        const auto said = pack(m.list, m.file);
        const std::pair<const char*, std::function<void()>> tests[] = {{"round", [&] { test_round(m, work / "a", said); }}, {"differing", [&] { test_differing(m, work); }}, {"broken", [&] { test_broken(m, work); }},
                                                                       {"hostile", [&] { test_hostile(m, work); }}, {"time", [&] { test_time(m, work); }}, {"stop", [&] { test_stop(m, work); }}, {"real", [&] { if (count > 2) test_real(list[2], work); }}};
        for (const auto& [name, run] : tests) {
            const int before = failures;
            const auto why = error(run);
            if (!why.empty()) { ++failures; std::printf("%s: %s\n", name, why.c_str()); }
            std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
        }
    } catch (const std::exception& e) { ++failures; std::printf("%s\n", e.what()); }
    if (!failures) { std::error_code none; fs::remove_all(work, none); }
    return failures ? 1 : 0;
}
