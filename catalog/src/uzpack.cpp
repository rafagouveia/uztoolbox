// A creature with all its originals in one file, by command line. Which files go in is said by Pipeline/package/choose.py.
//   uzpack pack LIST.json OUT.uzpack [--threads N]
//   uzpack list FILE.uzpack [--files]
//   uzpack check FILE.uzpack [--threads N]             makes every file and compares it, writes nothing
//   uzpack import FILE.uzpack --root FOLDER [--keep | --replace] [--threads N]
// Ends with 0, with 1 and the reason, or with 3: files with other content are there and nothing was imported.
#include "package.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace {
std::string narrow(const std::filesystem::path& p) { const auto s = p.generic_u8string(); return {s.begin(), s.end()}; }
double mb(std::uint64_t n) { return static_cast<double>(n) / 1e6; }
}

int main([[maybe_unused]] int count, [[maybe_unused]] char** given) {
    using namespace catalog::package;
    try {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
        wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);   // the names of files in any letters
#else
        char** list = given;
#endif
        std::vector<std::filesystem::path> names;
        std::filesystem::path root;
        Differing differing = Differing::Stop;
        bool files = false;
        Job job;
        for (int i = 1; i < count; ++i) {
            const std::filesystem::path given_word = list[i];
            const auto a = given_word.wstring();
            if (a == L"--root" && i + 1 < count) root = list[++i];
            else if (a == L"--threads" && i + 1 < count) job.threads = static_cast<unsigned>(std::max(1, std::min(64, std::atoi(narrow(list[++i]).c_str()))));
            else if (a == L"--keep") differing = Differing::Keep;
            else if (a == L"--replace") differing = Differing::Replace;
            else if (a == L"--files") files = true;
            else if (a.starts_with(L"--")) throw std::runtime_error("unknown or incomplete option " + narrow(a));
            else names.push_back(given_word);
        }
        const auto what = names.empty() ? std::string() : narrow(names[0]);
        const auto want = [&](std::size_t n) { if (names.size() != n) throw std::runtime_error("uzpack pack LIST.json OUT.uzpack | list FILE | check FILE | import FILE --root FOLDER [--keep | --replace]"); };
        std::string last;
        int told = -1;
        const auto start = std::chrono::steady_clock::now();
        const auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
        job.progress = [&](const char* step, std::uint64_t done, std::uint64_t total) {
            const int part = total ? static_cast<int>(done * 10 / total) : 10;
            if (last == step && part == told) return;
            last = step;
            told = part;
            std::fprintf(stderr, "%s %d %% (%.0f s)\n", step, part * 10, seconds());
        };
        if (what == "pack") {
            want(3);
            std::ifstream in(names[1], std::ios::binary);
            if (!in) throw std::runtime_error("Cannot read " + narrow(names[1]));
            const auto p = pack(nlohmann::json::parse(in), names[2], job);
            std::printf("%llu files, %.1f MB, packed into %.1f MB (%.1f %%) in %.0f s\n", p.files, mb(p.bytes), mb(p.size), 100.0 * static_cast<double>(p.size) / static_cast<double>(std::max<std::uint64_t>(p.bytes, 1)), seconds());
            std::printf("equal to another: %llu files, %.1f MB; put together from parts: %llu files, %.1f MB; tried and kept whole: %llu\n", p.same_files, mb(p.same_bytes), p.made_files, mb(p.made_bytes), p.whole);
        } else if (what == "list") {
            want(2);
            const auto head = read(names[1]);
            std::printf("%s (%s), %s: %zu files, %.1f MB unpacked, %.1f MB here\n", head["name"].get<std::string>().c_str(), head["id"].get<std::string>().c_str(), head["date"].get<std::string>().c_str(), head["files"].size(), mb(head["bytes"]), mb(std::filesystem::file_size(names[1])));
            if (files) for (const auto& f : head["files"]) std::printf("%s %12llu  %s\n", f["sha256"].get<std::string>().c_str(), f["size"].get<unsigned long long>(), f["path"].get<std::string>().c_str());
        } else if (what == "check") {
            want(2);
            check(names[1], job);
            std::printf("whole: every file comes out as it went in (%.0f s)\n", seconds());
        } else if (what == "import") {
            want(2);
            if (root.empty()) throw std::runtime_error("--root is missing: the project folder that the creature goes into");
            const auto done = unpack(names[1], root, differing, job);
            for (std::size_t i = 0; i < done.differing.size() && i < 20; ++i) std::printf("other content here: %s\n", done.differing[i].c_str());
            if (done.differing.size() > 20) std::printf("and %zu more\n", done.differing.size() - 20);
            if (!done.differing.empty() && differing == Differing::Stop) {
                std::printf("Nothing was imported: %zu files are there with other content. --keep leaves them as they are, --replace moves them to Temp/before-import of the creature.\n", done.differing.size());
                return 3;
            }
            std::printf("%llu files written, %llu were there already, %zu %s; %s the list of the catalogue (%.0f s)\n", done.written, done.same, done.differing.size(), differing == Differing::Replace ? "replaced" : "left as they were", done.listed ? "in" : "not put in", seconds());
        } else want(0), throw std::runtime_error("pack, list, check or import");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
