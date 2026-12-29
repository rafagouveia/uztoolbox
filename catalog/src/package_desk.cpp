#include "package_desk.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shobjidl.h>
#else
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace catalog {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
fs::path wide_of(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string words_of_error(const std::exception& e) {   // of the standard library and of Windows they come in the language and the code page of the system
    if (dynamic_cast<const std::bad_alloc*>(&e)) return "There is not enough memory.";
    if (const auto* f = dynamic_cast<const fs::filesystem_error*>(&e)) {
        const auto at = f->path1().generic_u8string();
        const std::string file(at.begin(), at.end());
        if (f->code() == std::errc::no_space_on_device) return "The disk is full: " + file;
        if (f->code() == std::errc::permission_denied) return "Another program holds this file, or it may not be written: " + file;
        return "A file could not be read or written: " + file;
    }
    return e.what();
}

std::string gigabytes(std::uint64_t bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / 1e9);
    return text;
}

void need_room(const fs::path& at, std::uint64_t bytes) {
    std::error_code none;
    auto there = fs::absolute(at, none);
    while (!there.empty() && !fs::exists(there, none) && there != there.parent_path()) there = there.parent_path();
    const auto room = fs::space(there, none);
    if (!none && room.available < bytes) throw std::runtime_error("There is not enough room on the disk: " + gigabytes(bytes) + " are needed, " + gigabytes(room.available) + " are free.");
}

#ifdef _WIN32
std::optional<fs::path> dialog(HWND owner, bool save, const std::wstring& name) {
    thread_local const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(apartment)) throw std::runtime_error("Windows could not show its file window.");
    IFileDialog* d = nullptr;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) throw std::runtime_error("Windows could not show its file window.");
    const std::unique_ptr<IFileDialog, void (*)(IFileDialog*)> held(d, [](IFileDialog* p) { p->Release(); });
    const COMDLG_FILTERSPEC kinds[] = {{L"Package of a model", L"*.uzpack"}};
    d->SetFileTypes(1, kinds);
    d->SetDefaultExtension(L"uzpack");
    d->SetTitle(save ? L"Export package" : L"Import package");
    if (save) d->SetFileName(name.c_str());
    if (d->Show(owner) != S_OK) return {};   // nothing was chosen
    IShellItem* item = nullptr;
    if (FAILED(d->GetResult(&item))) return {};
    wchar_t* path = nullptr;
    const bool ok = SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path));
    item->Release();
    if (!ok) throw std::runtime_error("This place is not a folder of the computer.");
    fs::path chosen(path);
    CoTaskMemFree(path);
    return chosen;
}
#endif
}  // namespace

struct PackageDesk::Shared {
    std::atomic<bool> cancel = false, news = false;
    std::mutex lock;
    Told told;
    ULONGLONG said = 0;
};

// What the dialog said. On Linux it answers later and from any thread, perhaps when the desk is gone: so it belongs to both.
struct PackageDesk::Asked {
    std::mutex lock;
    HANDLE wake{};
    bool save = false, over = false;
    std::optional<fs::path> chosen;
    std::string why;
};

PackageDesk::PackageDesk(fs::path root, HANDLE wake)
    : root_(std::move(root)), scratch_(root_ / "Pipeline/panel/cache/package"), wake_(wake), shared_(std::make_shared<Shared>()), worker_(std::make_unique<Worker>(wake, "package")) {}

PackageDesk::~PackageDesk() {
    if (asked_) { const std::lock_guard hold(asked_->lock); asked_->over = true; }   // nobody waits for it any more
    shared_->cancel = true;
    worker_.reset();
    looker_.reset();
    std::error_code none;
    fs::remove_all(scratch_, none);
}

void PackageDesk::begin(Step step) {
    step_ = step;
    why_.clear();
    since_ = GetTickCount64();
    shared_ = std::make_shared<Shared>();   // what an older part still says does not count
}

package::Job PackageDesk::job() const {
    package::Job j;
    j.threads = std::clamp(std::thread::hardware_concurrency() / 2, 2u, 6u);   // the drawing and the owner's other programs go on
    j.cancel = &shared_->cancel;
    j.progress = [s = shared_, wake = wake_](const char* what, std::uint64_t done, std::uint64_t total) {
        const std::lock_guard hold(s->lock);
        const auto now = GetTickCount64();
        const bool other = s->told.what != what;
        s->told = {what, done, total};
        if (!other && now - s->said < 200) return;   // five times a second are enough for the eye
        s->said = now;
        s->news = true;
        SetEvent(wake);
    };
    return j;
}

PackageDesk::Told PackageDesk::told() const {
    const std::lock_guard hold(shared_->lock);
    return shared_->told;
}

double PackageDesk::seconds() const { return static_cast<double>(GetTickCount64() - since_) / 1000; }

void PackageDesk::failed(const std::string& why) {
    step_ = Step::Failed;
    why_ = shared_->cancel ? exports_ ? "Stopped. No package was written." : "Stopped. Nothing was imported." : why;
}

// ---- export

bool PackageDesk::begin_export(const std::string& id, const std::string& name) {
    if (busy() || asking_) return false;
    exports_ = true;
    id_ = id;
    name_ = name;
    found_ = {};
    file_.clear();
    begin(Step::Looking);
    std::error_code none;
    if (!fs::exists(root_ / "Pipeline/package/choose.py", none)) return failed("This folder only holds imported models. A package is made in the folder of the studio."), true;
    fs::create_directories(scratch_, none);
    for (const auto* old : {"list.json", "result.json"}) fs::remove(scratch_ / old, none);
    const auto quoted = [](const fs::path& p) { return L"\"" + p.wstring() + L"\""; };
    // Accounts, keys and files of others always stop it: they are never let through here.
    looker_ = std::make_unique<Child>();
    if (!looker_->start(std::wstring(kPython) + L" " + quoted(root_ / "Pipeline/package/choose.py") + L" " + quoted(wide_of(id)) + L" --root " + quoted(root_) + L" --out " + quoted(scratch_ / "list.json") +
                           L" --result " + quoted(scratch_ / "result.json") + L" --accept paths,creatures",
                       root_, scratch_ / "choose.log"))
        failed("Python was not found. It is needed to choose and check the files.");
    return true;
}

void PackageDesk::looked(DWORD code) {
    json said;
    if (std::ifstream in(scratch_ / "result.json", std::ios::binary); in) said = json::parse(in, nullptr, false);
    if ((code != 0 && code != 3) || !said.is_object()) {
        std::string line, last;
        for (std::ifstream log(scratch_ / "choose.log", std::ios::binary); std::getline(log, line);) if (const auto end = line.find_last_not_of(" \r"); end != line.npos) last = line.substr(0, end + 1);
        return failed(last.empty() ? "Python was not found, or it ended without a word. It is needed to choose and check the files." : "The files could not be checked: " + last);
    }
    found_.files = said.value("files", 0ull);
    found_.bytes = said.value("bytes", 0ull);
    found_.left = said.value("left", json::array()).size();
    const auto others = said.value("others", json::object());
    found_.others = others.value("files", 0ull);
    found_.names = others.value("names", std::vector<std::string>());
    for (const auto& s : said.value("stops", json::array())) found_.stops.push_back({s.value("what", ""), s.value("count", 0ull), s.value("files", std::vector<std::string>())});
    step_ = code == 3 || !found_.stops.empty() ? Step::Stopped : Step::Ready;
}

bool PackageDesk::pack_to(fs::path file) {
    if (step_ != Step::Ready) return false;
    file_ = std::move(file);
    begin(Step::Packing);
    worker_->post([this, j = job(), s = shared_, list = scratch_ / "list.json", out = file_, bytes = found_.bytes]() -> Worker::Apply {
        try {
            std::ifstream in(list, std::ios::binary);
            if (!in) throw std::runtime_error("The list of the files is gone. Start the export again.");
            need_room(out.parent_path(), bytes / 2);   // about what the largest one took so far
            const auto packed = package::pack(json::parse(in), out, j);
            return [this, packed] { packed_ = packed; step_ = Step::Packed; };
        } catch (const std::exception& e) {
            const auto why = words_of_error(e);
            return [this, why] { failed(why); };
        }
    });
    return true;
}

// ---- import

bool PackageDesk::begin_import(fs::path file) {
    if (busy() || asking_) return false;
    exports_ = false;
    file_ = std::move(file);
    const auto stem = file_.stem().u8string();
    name_.assign(stem.begin(), stem.end());   // until its head is read
    id_.clear();
    imported_ = {};
    head_files_ = head_bytes_ = 0;
    import_now(package::Differing::Stop);
    return true;
}

bool PackageDesk::import_with(package::Differing differing) {
    if (step_ != Step::Differs || differing == package::Differing::Stop) return false;
    import_now(differing);
    return true;
}

void PackageDesk::import_now(package::Differing differing) {
    begin(Step::Importing);
    worker_->post([this, j = job(), s = shared_, file = file_, root = root_, differing]() -> Worker::Apply {
        std::string id, name;
        std::uint64_t files = 0, bytes = 0;
        try {
            const auto head = package::read(file);
            id = head.at("id").get<std::string>();
            name = head.at("name").get<std::string>();
            files = head.at("files").size();
            for (const auto& f : head.at("files")) bytes += f.at("size").get<std::uint64_t>();
            const auto done = package::unpack(file, root, differing, j);
            return [this, id, name, files, bytes, done, differing] {
                id_ = id;
                name_ = name;
                head_files_ = files;
                head_bytes_ = bytes;
                imported_ = done;
                step_ = differing == package::Differing::Stop && !done.differing.empty() ? Step::Differs : Step::Imported;
            };
        } catch (const std::exception& e) {
            const auto why = words_of_error(e);
            return [this, id, name, why] {
                if (!name.empty()) id_ = id, name_ = name;
                failed(why);
            };
        }
    });
}

// ---- both

void PackageDesk::ask(HWND owner, bool save) {
    if (busy() || asking_ || (save && step_ != Step::Ready)) return;
    asking_ = true;
#ifdef _WIN32
    worker_->post([this, owner, save, name = wide_of(name_).wstring()]() -> Worker::Apply {
        std::optional<fs::path> chosen;
        std::string why;
        try { chosen = dialog(owner, save, name); } catch (const std::exception& e) { why = words_of_error(e); }
        return [this, save, chosen, why] {
            asking_ = false;
            if (!why.empty()) { exports_ = save; begin(Step::Failed); why_ = why; }
            else if (chosen) save ? pack_to(*chosen) : begin_import(*chosen);
        };
    });
#else
    asked_ = std::make_shared<Asked>();
    asked_->wake = wake_;
    asked_->save = save;
    static constexpr SDL_DialogFileFilter kKinds[] = {{"Package of a model", "uzpack"}};
    const auto told = [](void* mine, const char* const* list, int) {
        const std::unique_ptr<std::shared_ptr<Asked>> held(static_cast<std::shared_ptr<Asked>*>(mine));
        auto& a = **held;
        const std::lock_guard hold(a.lock);
        if (a.over) return;
        if (!list) a.why = std::string("The system could not show its file window: ") + SDL_GetError();
        else if (*list) a.chosen = wide_of(*list);
        a.over = true;
        SetEvent(a.wake);
    };
    auto* mine = new std::shared_ptr<Asked>(asked_);
    if (save) SDL_ShowSaveFileDialog(told, mine, owner, kKinds, 1, (name_ + ".uzpack").c_str());
    else SDL_ShowOpenFileDialog(told, mine, owner, kKinds, 1, nullptr, false);
#endif
}

void PackageDesk::ask_place(HWND owner) { ask(owner, true); }
void PackageDesk::ask_package(HWND owner) { ask(owner, false); }

void PackageDesk::cancel() {
    if (!busy()) return;
    shared_->cancel = true;
    if (step_ == Step::Looking) {   // nothing of it is needed: ended at once
        looker_.reset();
        failed({});
    }
}

void PackageDesk::close() {
    if (busy() || asking_) return;
    step_ = Step::Closed;
    std::error_code none;
    fs::remove_all(scratch_, none);
}

bool PackageDesk::poll() {
    bool news = worker_->run_finished();
    if (const auto code = looker_ ? looker_->finished() : std::nullopt) {
        looked(*code);
        news = true;
    }
#ifndef _WIN32
    if (asked_) if (std::unique_lock hold(asked_->lock); asked_->over) {
        const auto a = asked_;
        hold.unlock();
        asked_.reset();
        asking_ = false;
        if (a->chosen && a->save && a->chosen->extension() != ".uzpack") *a->chosen += ".uzpack";
        if (!a->why.empty()) { exports_ = a->save; begin(Step::Failed); why_ = a->why; }
        else if (a->chosen) a->save ? pack_to(*a->chosen) : begin_import(*a->chosen);
        news = true;
    }
#endif
    return shared_->news.exchange(false) || news;
}

}  // namespace catalog
