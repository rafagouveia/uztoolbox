#pragma once
#include "uzasset/cook_preview.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/inspection.hpp"
#include "uzasset/jobs.hpp"
#include "uzasset/operations.hpp"
#include "uzasset/preview.hpp"
#include "uzasset/uv_canvas.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The workbench without its window: what it loads, verifies, submits and says. workbench.cpp (Win32) and
// workbench_linux.cpp (SDL) derive their windows from Model and show what it holds.
namespace uzasset::workbench {
namespace fs = std::filesystem;

std::wstring widen(const std::string& text);
std::string narrow(const std::wstring& text);
std::wstring number(double value, int decimals);
std::string text_of(const nlohmann::json& value);
fs::path executable_path(); // of UzAsset3D
std::uint64_t ticks(); // milliseconds since some moment before this process
// Test hook: the value of an environment variable, or nullopt when unset (UZASSET_TEST_* switches only).
std::optional<std::wstring> test_value(const wchar_t* variable);

// A job output the user opened: the store, the job and the output file, with the hash its receipt records.
struct JobSelection {
    fs::path store;
    std::string job, output, sha256;
};

// The PBR textures of a GLB as the UV view can show them (phase18 1.4 "PBR channels"): embedded PNG images, kept as they
// are in the file and decoded when one of their channels is chosen; an image that cannot be shown keeps the reason.
struct TextureImage {
    std::vector<std::uint8_t> png;
    std::string mime, error;
};
struct Pixels {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;   // top row first
};
struct MaterialTextures {
    std::optional<std::size_t> base_color, normal, metallic_roughness, occlusion, emissive; // image indices
};

struct Document {
    fs::path path;
    LoadedMesh loaded;
    InspectionReport report;
    std::vector<std::uint32_t> overlaps;  // Overlap pairs per source triangle.
    std::vector<std::size_t> diagnostic;  // Indices into report.faces, ascending triangle.
    struct Domain { std::uint32_t id{}; std::size_t faces{}, diagnostic{}; };
    std::vector<Domain> domains;
    std::vector<TextureImage> images;         // glTF image index -> its bytes or the reason
    std::vector<MaterialTextures> materials;  // glTF material index -> its texture images
    std::string texture_note;                 // why no texture is available, when none is
    // Source material features the UV channels and the 3D material views do not render (cook_preview.hpp).
    std::vector<PreviewMaterialNotice> material_notices;
    std::size_t material_notices_omitted{};
};

// The texture channels a material offers to the UV view: name, image, the channel extraction (0 = RGB, 1..3 = one
// channel as grey) and the cook channel the 3D preview shows for it (cook_preview.hpp kCookChannels).
struct TextureChannel { std::wstring name; std::size_t image{}; int channel{}; const char* cook{}; };

enum class JobKind { load, cook, store, verify, service, submit, compare };
enum class Intent { show, open, restore };

struct JobResult {
    JobKind kind{};
    std::unique_ptr<Document> document;
    nlohmann::json manifest;
    std::string error;
    fs::path store;
    std::vector<StoredJob> jobs;          // store listing
    std::optional<StoredJob> job;         // verified job
    Intent intent{};
    std::optional<JobSelection> wanted;   // restore: the exact saved output and hash
    bool cancelled{};
    std::uint64_t generation{};          // request generation that started this job
    std::unique_ptr<JobService> service;  // service: the writable service opened on the worker
    std::string job_id, job_state;        // submit: the submitted job and its terminal state
    ImageComparison comparison;           // compare: the CPU comparison of two capture PNGs
    fs::path first, second, difference;   // compare: its inputs and the published difference image
};

class Model {
public:
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;
    virtual ~Model() = default;

protected:
    explicit Model(fs::path input) : input_(std::move(input)) {}

    // What the window shows. It is called on the window's thread only.
    virtual void update_commands() = 0;
    virtual void update_status() = 0;
    virtual void report_error(const std::wstring& text) noexcept = 0;
    virtual void show_details(const std::wstring& text) = 0; // lines end in \r\n
    virtual void show_document() = 0;   // document_ was loaded: fill the UV view, the lists and the title
    virtual void clear_document() = 0;  // empty them, then drop document_ and material_
    virtual void show_jobs() = 0;       // jobs_ of store_ were listed; none is selected
    virtual void select_job_row(const std::string& id) = 0;
    virtual std::optional<std::size_t> selected_job_index() const = 0;
    virtual std::optional<std::size_t> selected_face() const = 0;
    // The 3D preview of UzEngine, which only the Windows window has.
    virtual bool preview_open() const { return false; }
    virtual void finish_cook(JobResult*) {} // null: the cook did not even report

    // Commands report failures in the status bar; nothing escapes a window procedure.
    template<class F> void guarded(F&& action) noexcept {
        try {
            action();
        } catch (const std::exception& error) {
            report_error(widen(error.what()));
        } catch (...) {
            report_error(L"Unexpected internal error");
        }
    }

    // The window is woken from the worker when a job is done, and then calls on_job_done() on its own thread.
    void wake_with(std::function<void()> wake) { shared_->wake = std::move(wake); }
    void on_job_done();
    void begin_job(JobKind kind, std::function<JobResult()> work);

    void open_input();            // the asset or store named at the start, else the saved result
    void start_load(const fs::path& requested, std::optional<JobSelection> job = std::nullopt);
    void reload();                // a job result reloads through its receipt checks again
    void open_store(const fs::path& requested, std::optional<JobSelection> restore = std::nullopt);
    void show_selected_job();
    void open_selected_job();
    void open_service(const fs::path& root, const fs::path& store);
    void submit_spec(const nlohmann::json& spec);
    void cancel_submission();
    void repair_selected_face();
    void compare_captures(const fs::path& first, const fs::path& second, const fs::path& difference);

    // What a submission of `descriptor` starts from: its request (JSON) and the hints to its parameters.
    std::pair<std::string, std::string> submission_template(const ops::Descriptor& descriptor) const;
    std::optional<std::uint32_t> texture_material() const;
    std::vector<std::pair<std::wstring, std::optional<std::uint32_t>>> material_rows() const;
    void list_channels();         // channels_ of the current material
    std::wstring channel_text(const TextureChannel& channel) const;
    bool choose_channel(std::size_t row); // row 0 is the checker; false: message_ says why it stays
    std::vector<std::size_t> list_faces(std::size_t most); // indices into report.faces the list shows; sets matching_
    std::wstring row_text(const FaceDiagnostic& face) const;
    std::wstring job_row_text(const StoredJob& job) const;

    // The status line. The 3D preview adds what its camera is and what it does.
    struct PreviewStatus {
        std::wstring selection;               // after the selected triangle
        std::vector<std::wstring> view, work; // camera and channel; running, last capture
    };
    std::wstring status_text(const PreviewStatus& preview = {}) const;

    void stop_jobs() noexcept;    // no job reports back from here on
    bool wait_for_jobs(std::chrono::milliseconds limit) noexcept; // false: one is still running
    void close_service() noexcept;

    fs::path input_, path_;
    fs::path executable_ = executable_path(); // of UzAsset3D, which the job service starts its workers from
    std::unique_ptr<Document> document_;
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    JobKind job_kind_{};
    bool busy_{};
    std::wstring message_;
    std::size_t shown_{}, matching_{};
    std::optional<std::uint32_t> material_;
    fs::path store_;                              // Job store being browsed (read-only).
    std::vector<StoredJob> jobs_;                 // Its jobs as last listed; reread before any use.
    std::unique_ptr<JobService> service_;         // Writable service deliberately opened here (holds the store lock).
    fs::path service_root_, service_store_;
    std::optional<JobSelection> loaded_job_;      // Job output currently shown.
    std::optional<std::pair<std::size_t, Pixels>> decoded_; // The image last shown: its other channels need no decoding.
    std::vector<TextureChannel> channels_;   // The channel combo's entries after "Checker", for the chosen material.
    UvBackground background_;                // The texture channel the UV view borrows while a channel is chosen.

private:
    // Shared with the worker; the worker wakes the window only while it is not closing.
    struct Shared {
        std::mutex mutex;
        std::condition_variable done;
        std::function<void()> wake;
        bool closing{}, running{};
        std::unique_ptr<JobResult> result;
    };

    bool schedule(std::function<void()> action);
    void start_store(const fs::path& folder, std::optional<JobSelection> restore);
    void start_verify(const fs::path& store, const std::string& id, Intent intent, std::optional<JobSelection> wanted);
    void restore_selection();
    void finish_load(JobResult& result);
    void finish_service(JobResult& result);
    void finish_submit(JobResult& result);
    void finish_store(JobResult& result);
    void finish_verify(JobResult& result);
    void finish_compare(JobResult& result);

    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    std::thread worker_;
    std::function<void()> next_;  // Store/verify request waiting for a cancelled one to report back.
    std::uint64_t generation_{};  // Bumped by every store/verify request; older completions are superseded.
    std::string open_after_listing_;              // Submitted job to select (and open when it succeeded) once listed.
    bool open_submitted_{};
    std::optional<JobSelection> pending_job_;     // Job output being loaded; checked against its receipt hash.
};

} // namespace uzasset::workbench
