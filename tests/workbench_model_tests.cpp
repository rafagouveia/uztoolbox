// The workbench without a window: what Model loads, lists, selects, submits, repairs, verifies and says.
#include "uzasset/workbench_model.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iostream>

using namespace uzasset;
using namespace uzasset::workbench;
using Json = nlohmann::json;

namespace {
int checks = 0;
void check(bool value, const std::string& what) {
    if (!value) throw std::runtime_error(what);
    ++checks;
}

// A window that only remembers what it was told to show.
class Desk final : public Model {
public:
    explicit Desk(const fs::path& input) : Model(input) {
#ifdef _WIN32
        executable_.replace_filename(L"UzAsset3D.exe");
#endif
        wake_with([this] {
            std::lock_guard lock(mutex_);
            ++woken_;
            ready_.notify_all();
        });
    }
    ~Desk() override {
        stop_jobs();
        if (!wait_for_jobs(std::chrono::seconds(30))) std::abort();
        close_service();
    }

    using Model::busy_, Model::cancel_submission, Model::channel_text, Model::channels_, Model::choose_channel, Model::compare_captures,
        Model::document_, Model::background_, Model::list_channels, Model::list_faces, Model::loaded_job_, Model::material_, Model::material_rows,
        Model::matching_, Model::message_, Model::jobs_, Model::open_input, Model::open_selected_job, Model::open_service, Model::open_store,
        Model::reload, Model::repair_selected_face, Model::row_text, Model::service_, Model::show_selected_job, Model::status_text,
        Model::submission_template, Model::submit_spec, Model::start_load;

    // What the window does when it is woken, until no job is left.
    void settle() {
        while (busy_) {
            std::unique_lock lock(mutex_);
            if (!ready_.wait_for(lock, std::chrono::seconds(60), [&] { return woken_ > 0; })) throw std::runtime_error("a job never reported back");
            --woken_;
            lock.unlock();
            guarded([&] { on_job_done(); });
        }
    }
    bool says(const wchar_t* text) const { return message_.find(text) != std::wstring::npos; }
    void run(const std::function<void()>& command) { guarded(command); settle(); }
    void select(const std::string& id) { select_job_row(id); }

    std::optional<std::size_t> job, face;
    std::wstring details;
    int documents = 0;

private:
    void update_commands() override {}
    void update_status() override {}
    void report_error(const std::wstring& text) noexcept override { message_ = L"Error: " + text; }
    void show_details(const std::wstring& text) override { details = text; }
    void show_document() override { ++documents; face.reset(); list_channels(); }
    void clear_document() override { document_.reset(); material_.reset(); face.reset(); channels_.clear(); }
    void show_jobs() override { job.reset(); }
    void select_job_row(const std::string& id) override {
        job.reset();
        for (std::size_t i = 0; i < jobs_.size(); ++i) if (jobs_[i].id == id) job = i;
    }
    std::optional<std::size_t> selected_job_index() const override { return job; }
    std::optional<std::size_t> selected_face() const override { return face; }

    std::mutex mutex_;
    std::condition_variable ready_;
    int woken_ = 0;
};

struct Folder {
    fs::path path = fs::temp_directory_path() / ("uzasset-workbench-" + std::to_string(ticks()) + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this) >> 4 & 0xFFFFF));
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code error; fs::remove_all(path, error); }
};

void write(const fs::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    if (!file) throw std::runtime_error("cannot write a fixture");
}

// Two texels: red over blue. A PNG with one stored block.
std::string png() {
    const auto word = [](std::uint32_t v) { return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; };
    const auto chunk = [&](const std::string& body) {
        std::uint32_t crc = ~0u;
        for (const unsigned char c : body) { crc ^= c; for (int k = 0; k < 8; ++k) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0); }
        return word(static_cast<std::uint32_t>(body.size() - 4)) + body + word(~crc);
    };
    const std::string rows{0, char(255), 0, 0, char(255), 0, 0, 0, char(255), char(255)};
    std::uint32_t a = 1, b = 0;
    for (const unsigned char c : rows) { a = (a + c) % 65521; b = (b + a) % 65521; }
    const std::string size{char(rows.size()), 0, char(~rows.size()), char(255)};
    return "\x89PNG\r\n\x1a\n" + chunk("IHDR" + word(1) + word(2) + std::string{8, 6, 0, 0, 0}) + chunk("IDAT\x78\x01\x01" + size + rows + word(b << 16 | a)) + chunk("IEND");
}

// One triangle per entry of `uvs`, each with a material of its own when there are images.
std::string glb(const std::vector<std::array<float, 6>>& uvs, const std::vector<std::string>& images = {}) {
    std::string bin;
    Json views = Json::array(), accessors = Json::array(), primitives = Json::array();
    const auto put = [&](const void* data, std::size_t size) {
        while (bin.size() % 4) bin += '\0';
        views.push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", size}});
        bin.append(static_cast<const char*>(data), size);
        return views.size() - 1;
    };
    for (std::size_t i = 0; i < uvs.size(); ++i) {
        const float x = static_cast<float>(i);
        const float at[9] = {x, 0, 0, x + 1, 0, 0, x, 1, 0};
        accessors.push_back({{"bufferView", put(at, sizeof at)}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}, {"min", {x, 0, 0}}, {"max", {x + 1, 1, 0}}});
        accessors.push_back({{"bufferView", put(uvs[i].data(), sizeof uvs[i])}, {"componentType", 5126}, {"count", 3}, {"type", "VEC2"}});
        primitives.push_back({{"attributes", {{"POSITION", 2 * i}, {"TEXCOORD_0", 2 * i + 1}}}});
        if (!images.empty()) primitives.back()["material"] = i;
    }
    Json json{{"asset", {{"version", "2.0"}}}, {"scene", 0}, {"scenes", Json::array({{{"nodes", {0}}}})}, {"nodes", Json::array({{{"mesh", 0}}})}, {"meshes", Json::array({{{"primitives", primitives}}})}, {"accessors", accessors}};
    for (std::size_t i = 0; i < images.size(); ++i) {
        json["images"].push_back({{"bufferView", put(images[i].data(), images[i].size())}, {"mimeType", "image/png"}});
        json["textures"].push_back({{"source", i}});
    }
    if (!images.empty())
        for (std::size_t i = 0; i < uvs.size(); ++i) json["materials"].push_back({{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", i % images.size()}}}, {"metallicRoughnessTexture", {{"index", i % images.size()}}}}}});
    while (bin.size() % 4) bin += '\0';
    json["bufferViews"] = views;
    json["buffers"] = Json::array({{{"byteLength", bin.size()}}});
    std::string text = json.dump();
    while (text.size() % 4) text += ' ';
    const auto word = [](std::size_t v) { return std::string{char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; };
    return "glTF" + word(2) + word(28 + text.size() + bin.size()) + word(text.size()) + "JSON" + text + word(bin.size()) + std::string("BIN\0", 4) + bin;
}

constexpr std::array<float, 6> kWhole{.1f, .9f, .9f, .9f, .1f, .1f}, kSqueezed{.5f, .5f, .5f, .5f, .5f, .5f};

void texts() {
    const std::string mixed = "a\xC3\xA7\xE6\xA8\xA1\xF0\x9F\x98\x80z";
    check(narrow(widen(mixed)) == mixed, "two, three and four byte characters survive both ways");
    check(narrow(widen("\xC3(\xE2\x82")).find("(") != std::string::npos, "a broken character does not take the next one with it");
    check(widen("\xED\xA0\x80").find(static_cast<wchar_t>(0xFFFD)) != std::wstring::npos, "a surrogate is not a character");
    check(number(1.005, 2).size() == 4 && number(-3, 0) == L"-3", "numbers have as many decimals as asked");
}

void documents(const fs::path& root) {
    write(root / widen("\xC3\xA7\xC3\xA3o.glb"), glb({kWhole, kSqueezed}, {png(), "\x89PNG broken"}));
    Desk desk(root / widen("\xC3\xA7\xC3\xA3o.glb"));
    desk.run([&] { desk.open_input(); });
    check(desk.document_ && desk.documents == 1, "the named asset is loaded: " + narrow(desk.message_));
    check(desk.document_->loaded.mesh.triangles.size() == 2 && desk.document_->diagnostic.size() == 1, "one of two faces has a finding");
    const auto rows = desk.material_rows();
    check(rows.size() == 3 && !rows[0].second && rows[2].second == 1u, "all materials and each of them can be chosen");
    check(desk.list_faces(10).size() == 1 && desk.matching_ == 1, "the finding is listed");
    check(desk.row_text(desk.document_->report.faces[desk.list_faces(10)[0]]).starts_with(L"#1  M1  degenerate_uv"), "a row names the face, its material and the finding");
    desk.material_ = 0;
    check(desk.list_faces(10).empty() && desk.matching_ == 0, "another material hides it");
    desk.list_channels();
    check(desk.channels_.size() == 3 && desk.channel_text(desk.channels_[0]) == L"Base colour (material 0)", "its texture offers three channels");
    check(desk.choose_channel(1) && desk.background_.width == 1 && desk.background_.height == 2, "the base colour is shown");
    check(desk.background_.bgra == std::vector<std::uint8_t>{0, 0, 255, 255, 255, 0, 0, 255}, "red over blue, as BGRA");
    check(desk.choose_channel(3) && desk.background_.bgra == std::vector<std::uint8_t>{0, 0, 0, 255, 255, 255, 255, 255}, "blue alone, as grey");
    check(desk.status_text().find(L"texture metallic (b) of material 0 (1x2)") != std::wstring::npos, "the status line names the channel");
    check(desk.choose_channel(0) && desk.background_.bgra.empty(), "row 0 is the checker");
    desk.material_ = 1;
    desk.list_channels();
    check(!desk.choose_channel(1) && desk.says(L"Error: texture Base colour of material 1: not a readable PNG"), "a broken image says why: " + narrow(desk.message_));
    desk.run([&] { desk.start_load(root / "missing.glb"); });
    check(!desk.document_ && desk.says(L"Error: cannot load missing.glb"), "a file that is not there leaves nothing open");
    write(root / "bad.glb", "glTF no");
    desk.run([&] { desk.start_load(root / "bad.glb"); });
    check(!desk.document_ && desk.says(L"Error: cannot load bad.glb"), "nor does one that is no GLB");
}

void jobs(const fs::path& root) {
    const auto store = root / "store";
    fs::create_directories(store);
    write(root / "squeezed.glb", glb({kWhole, kSqueezed}));
    std::string repaired;
    {
        Desk desk(root / "squeezed.glb");
        desk.run([&] { desk.open_input(); });
        desk.run([&] { desk.repair_selected_face(); });
        check(desk.says(L"Error"), "nothing is repaired without a service");
        desk.run([&] { desk.open_service(root, store); });
        check(desk.service_ != nullptr, "the writable service opens: " + narrow(desk.message_));
        desk.run([&] { desk.repair_selected_face(); });
        check(desk.documents == 1, "nothing is repaired without a face");
        desk.face = 1;
        desk.run([&] { desk.repair_selected_face(); });
        check(desk.documents == 2 && desk.loaded_job_ && desk.loaded_job_->output == "repaired.glb", "the repaired face opens as a verified result: " + narrow(desk.message_));
        check(desk.document_->diagnostic.empty(), "and has no finding left");
        check(desk.job && desk.details.find(L"Operation: uv.repair v1") != std::wstring::npos, "its job is selected and described");
        repaired = desk.loaded_job_->job;

        const auto [request, hint] = desk.submission_template(*ops::find("uv.charts"));
        auto spec = Json::parse(request);
        check(spec.at("sources").contains("input") && hint.find("Sources are paths inside the service root") != std::string::npos, "a request starts from the registry");
        spec["operation"] = "uv.charts";
        spec["sources"]["input"] = "squeezed.glb";
        desk.run([&] { desk.submit_spec(spec); });
        check(desk.loaded_job_ && desk.loaded_job_->output == "charted.glb" && desk.jobs_.size() == 2, "a submitted operation opens its result: " + narrow(desk.message_));
        spec["parameters"]["resolution"] = "no number";
        desk.run([&] { desk.submit_spec(spec); });
        check(desk.says(L"Error") && desk.jobs_.size() == 2, "a wrong parameter is refused before anything is submitted");
        desk.select(repaired);
        desk.run([&] { desk.open_selected_job(); });
        check(desk.loaded_job_ && desk.loaded_job_->job == repaired, "an older result opens again");
        desk.run([&] { desk.reload(); });
        check(desk.loaded_job_ && desk.loaded_job_->job == repaired && desk.document_, "and reloads through its receipt");

        Desk second({});
        second.run([&] { second.open_service(root, store); });
        check(!second.service_ && second.says(L"Error: cannot open the writable job service"), "a store belongs to one service");
    }
    {
        Desk desk({});
        desk.run([&] { desk.open_input(); });
        check(desk.loaded_job_ && desk.loaded_job_->job == repaired && desk.document_, "the last result comes back at the next start: " + narrow(desk.message_));
    }
    { std::ofstream(store / "jobs" / repaired / "outputs/repaired.glb", std::ios::binary | std::ios::app) << "x"; }
    {
        Desk desk({});
        desk.run([&] { desk.open_input(); });
        check(!desk.document_ && desk.says(L"INTEGRITY FAILURE"), "a changed result is not opened: " + narrow(desk.message_));
        desk.run([&] { desk.open_store(store); });
        check(desk.jobs_.size() == 2 && !desk.job, "its store is listed all the same");
        desk.select(repaired);
        desk.run([&] { desk.show_selected_job(); });
        check(desk.details.find(L"INTEGRITY FAILURE") != std::wstring::npos, "and tells it in the details");
        desk.run([&] { desk.open_store(root); });
        check(desk.says(L"Error: cannot open job store"), "a folder without jobs is no store");
    }
}

void captures(const fs::path& root) {
    write(root / "one.png", png());
    write(root / "two.png", png());
    Desk desk({});
    desk.run([&] { desk.compare_captures(root / "one.png", root / "two.png", {}); });
    check(desk.details.find(L"Mismatching pixels: 0") != std::wstring::npos, "two equal captures match: " + narrow(desk.message_));
    desk.run([&] { desk.compare_captures(root / "one.png", root / "none.png", {}); });
    check(desk.says(L"Error"), "a missing one is an error");
}

// Closing never waits for the end of a load.
void closing(const fs::path& root) {
    write(root / "closing.glb", glb(std::vector<std::array<float, 6>>(200, kWhole)));
    Desk desk(root / "closing.glb");
    desk.open_input();
    check(desk.busy_, "a load runs beside the window");
}
} // namespace

int main() {
    try {
        Folder folder;
#ifdef _WIN32
        _wputenv_s(L"LOCALAPPDATA", (folder.path / "settings").c_str());
#else
        setenv("XDG_STATE_HOME", (folder.path / "settings").c_str(), 1);
#endif
        texts();
        documents(folder.path);
        jobs(folder.path);
        captures(folder.path);
        closing(folder.path);
        std::cout << "workbench_model_tests: " << checks << " assertions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "workbench_model_tests: " << error.what() << '\n';
        return 1;
    }
}
