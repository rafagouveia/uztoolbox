#include "now.hpp"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace catalog {
namespace {

constexpr double kPaintNote = 900;   // seconds: an older note of a paint was left by one that was stopped (NOW_SECONDS in portal.py)

bool running(DWORD pid) {
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

std::string squeezed(const std::string& name) {
    std::string out;
    for (const char c : name) if (std::isalnum(static_cast<unsigned char>(c))) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string small_first(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
    return s;
}

}  // namespace

std::vector<Job> read_jobs(const std::filesystem::path& folder, double now) {
    std::vector<Job> out;
    std::error_code none;
    for (std::filesystem::directory_iterator at(folder, none), end; !none && at != end; at.increment(none)) {
        if (at->path().extension() != ".json") continue;
        try {
            std::ifstream in(at->path(), std::ios::binary);
            const auto j = nlohmann::json::parse(in);
            if (j.at("format") != "uz.now/1" || now > j.at("until").get<double>()) continue;
            if (const auto pid = j.value("pid", 0); pid && !running(static_cast<DWORD>(pid))) continue;
            Job job{j.at("item"), j.at("step"), j.at("what"), j.value("pieces", std::vector<std::string>{}), 0, j.at("since"), j.value("waiting", false), {}};
            if (const auto about = j.find("about"); about != j.end() && about->is_number()) job.about = about->get<double>();
            out.push_back(std::move(job));
        } catch (const nlohmann::json::exception&) {}   // one that is being written, or is gone: the next look has it
    }
    settle_queue(out);
    return out;
}

std::optional<Pointed> read_pointed(const std::filesystem::path& file, double now) {
    try {
        std::ifstream in(file, std::ios::binary);
        if (!in) return {};
        const auto j = nlohmann::json::parse(in);
        if (j.at("format") != "uz.show/1" || now > j.at("until").get<double>()) return {};
        Pointed out{j.at("id"), j.at("model"), j.value("mode", std::string()), j.value("clip", std::string()), j.value("words", std::string()), j.value("note", std::string()),
                    j.value("eye", std::vector<float>{}), j.value("time", -1.f), j.value("hide", std::vector<std::string>{}), j.value("only", std::string())};
        if (!out.eye.empty() && out.eye.size() != 3 && out.eye.size() != 6) return {};
        return out;
    } catch (const nlohmann::json::exception&) { return {}; }   // it is being written: the next look has it
}

std::optional<Hold> read_hold(const std::filesystem::path& file, double now) {
    try {
        std::ifstream in(file, std::ios::binary);
        if (!in) return {};
        const auto j = nlohmann::json::parse(in);
        const Hold hold{j.at("id"), j.at("until")};
        if (j.at("format") != "uz.hold/1" || now >= hold.until || hold.until - now > kLongestHold) return {};
        return hold;
    } catch (const nlohmann::json::exception&) { return {}; }
}

static std::filesystem::path answer_file(const std::filesystem::path& folder, const ToSee& item) { return folder / "answers" / wide(item.key + '-' + std::to_string(item.version) + ".json"); }

std::vector<ToSee> read_to_see(const std::filesystem::path& folder) {
    std::vector<ToSee> out;
    std::error_code none;
    std::set<std::filesystem::path> answered;   // before the items: to_see.py takes the item away first, then its answer
    for (const auto& f : std::filesystem::directory_iterator(folder / "answers", none)) answered.insert(f.path().filename());
    for (const auto& f : std::filesystem::directory_iterator(folder, none)) {
        if (f.path().extension() != ".json") continue;
        try {
            std::ifstream in(f.path(), std::ios::binary);
            const auto j = nlohmann::json::parse(in);
            if (j.at("format") != "uz.to_see/1") continue;
            const auto name = f.path().stem().u8string();
            ToSee item{std::string(name.begin(), name.end()), j.at("title"), j.at("model"), j.value("tab", std::string()), j.value("picture", std::string()), j.value("look", std::string()), j.at("version"), j.at("ready")};
            if (!answered.contains(answer_file(folder, item).filename())) out.push_back(std::move(item));
        } catch (const nlohmann::json::exception&) {}   // it is being written: the next look has it
    }
    std::sort(out.begin(), out.end(), [](const ToSee& a, const ToSee& b) { return a.ready != b.ready ? a.ready > b.ready : a.key < b.key; });
    return out;
}

void answer(const std::filesystem::path& folder, const ToSee& item, bool accepted, const std::string& why, double now) {
    const auto file = answer_file(folder, item);
    auto part = file;
    part += ".part";
    std::filesystem::create_directories(file.parent_path());
    {
        std::ofstream out(part, std::ios::binary);
        out << nlohmann::json{{"format", "uz.seen/1"}, {"key", item.key}, {"version", item.version}, {"title", item.title}, {"model", item.model}, {"ready", item.ready}, {"answer", accepted ? "aceito" : "refazer"}, {"why", why}, {"time", now}}.dump(1);
        out.flush();
        if (!out) throw std::runtime_error("the answer cannot be written: " + file.string());
    }
    std::filesystem::rename(part, file);
}

void settle_queue(std::vector<Job>& jobs) {
    const auto place = [](const Job& j) { return std::make_tuple(j.waiting, j.waiting ? j.pieces.size() : 0, j.since, j.what); };
    std::sort(jobs.begin(), jobs.end(), [&](const Job& a, const Job& b) { return place(a) < place(b); });
    for (auto at = jobs.begin(); at != jobs.end();) {
        const bool queue = at->waiting && !at->pieces.empty();
        if (queue) std::erase_if(at->pieces, [&](const std::string& p) { return std::any_of(jobs.begin(), at, [&](const Job& j) { return j.item == at->item && makes(j, p); }); });
        at = queue && at->pieces.empty() ? jobs.erase(at) : std::next(at);
    }
}

std::vector<Job> paints_of(const Library& library, double now) {
    std::vector<Job> out;
    for (const auto& e : library.entries)
        for (const auto& m : e.models) {
            if (e.scenery || !m.variant.empty()) continue;
            for (const auto& s : m.steps) {
                const auto c = std::find_if(s.materials.begin(), s.materials.end(), [&](const Coat& coat) { return coat.since > 0 && now - coat.since < kPaintNote; });
                if (c != s.materials.end()) out.push_back({e.id, s.id, c->state == "now" ? "painting " + c->name : "the new paint is being exported", {}, 0, c->since, false, {}});
            }
        }
    return out;
}

float share_of(const Job& job, double now) { return job.about > 0 && !job.waiting ? static_cast<float>(std::clamp((now - job.since) / job.about, .02, .95)) : 0; }

std::string elapsed(double seconds) {
    const int s = std::max(0, static_cast<int>(seconds));
    char text[24];
    if (s < 3600) std::snprintf(text, sizeof text, "%d:%02d", s / 60, s % 60);
    else std::snprintf(text, sizeof text, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return text;
}

std::string step_title(const std::string& key) {
    static const std::map<std::string, const char*> titles{{"sketch", "Pre-high"}, {"source", "High"}, {"low_uv", "Low"}, {"hair", "Fur"}, {"engine_check", "Animation and engine"}, {"level", "Engine"}};
    if (const auto at = titles.find(key); at != titles.end()) return at->second;
    std::string s = key;
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

int step_of(const Listed& model, const std::string& key) {
    static const std::map<std::string, std::vector<const char*>> other{{"high", {"source"}}, {"fur", {"hair"}}, {"animation", {"engine_check"}}, {"engine", {"level", "engine_check"}}};   // as portal.py calls them
    const auto place = [&](const std::string& id) {
        const auto at = std::find_if(model.steps.begin(), model.steps.end(), [&](const Step& s) { return s.id == id; });
        return at == model.steps.end() ? -1 : static_cast<int>(at - model.steps.begin());
    };
    int at = place(key);
    if (const auto names = other.find(key); at < 0 && names != other.end())
        for (const auto* id : names->second) if (at < 0) at = place(id);
    return at;
}

bool makes(const Job& job, const std::string& piece) { return std::any_of(job.pieces.begin(), job.pieces.end(), [&](const std::string& p) { return squeezed(p) == squeezed(piece); }); }

std::string pieces_of(const Job& job) {
    std::string out;
    for (std::size_t i = 0; i < std::min<std::size_t>(job.pieces.size(), 2); ++i) out += (i ? ", " : "") + job.pieces[i];
    return job.pieces.size() > 2 ? out + " +" + std::to_string(job.pieces.size() - 2) : out;
}

std::string line_of(const Job& job, double now) {
    if (job.waiting && !job.pieces.empty()) return (job.pieces.size() == 1 ? job.pieces[0] + ": " + job.what : std::to_string(job.pieces.size()) + " in the queue") + ", " + elapsed(now - job.since);
    return (job.pieces.empty() ? job.what : step_title(job.step) + ": " + pieces_of(job)) + ", " + elapsed(now - job.since);
}

std::string count_of(const std::vector<Job>& jobs) {
    std::size_t work = 0, queue = 0;
    for (const auto& j : jobs) (j.waiting ? queue : work) += j.waiting ? std::max<std::size_t>(1, j.pieces.size()) : 1;
    if (!work && !queue) return "nothing at work now";
    std::string out = work ? std::to_string(work) + " at work" : "";
    if (queue) out += (work ? ", " : "") + std::to_string(queue) + " in the queue";
    return out;
}

std::vector<Change> changes_between(const Library& before, const Library& after, double now) {
    std::vector<Change> out;
    for (const auto& e : after.entries) {
        const auto old = std::find_if(before.entries.begin(), before.entries.end(), [&](const Entry& b) { return b.id == e.id; });
        if (old == before.entries.end()) continue;
        std::map<std::string, float> had;
        for (const auto& m : old->models) for (const auto& o : m.scene) if (!o.state.empty()) had[o.name] = o.share;
        for (const auto& m : e.models) {
            for (const auto& o : m.scene)
                if (const auto at = had.find(o.name); !o.state.empty() && at != had.end() && o.share > at->second) {
                    out.push_back({e.id, o.name, o.share >= 1 ? "finished" : small_first(o.state) + " ready", now});
                    had.erase(at);   // once, although several scenes show it
                }
            const auto was = std::find_if(old->models.begin(), old->models.end(), [&](const Listed& b) { return b.piece == m.piece; });
            if (was == old->models.end() || !m.variant.empty()) continue;
            for (const auto& s : m.steps) {
                const auto same = std::find_if(was->steps.begin(), was->steps.end(), [&](const Step& b) { return b.id == s.id; });
                if (s.done() && same != was->steps.end() && !same->done()) out.push_back({e.id, "", small_first(step_title(s.id)) + " ready", now});
            }
        }
    }
    return out;
}

}  // namespace catalog
