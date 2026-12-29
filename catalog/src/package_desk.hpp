// What the window does with packages (package.hpp): one export or one import at a time, beside the drawing. Knows nothing of ImGui, so that a test can do the same.
#pragma once
#include "background.hpp"
#include "package.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace catalog {

class PackageDesk {
public:
    enum class Step {
        Closed,
        Looking,     // which files go in, and what must not leave the computer (Pipeline/package/choose.py)
        Ready,       // it may be exported: found()
        Stopped,     // it may not: found().stops
        Packing, Packed,
        Importing,   // compared first; written when nothing differs, or as it was chosen
        Differs,     // files with other content are there, nothing was written: import_with(Keep or Replace)
        Imported,
        Failed       // why()
    };
    struct Found {
        std::uint64_t files = 0, bytes = 0;
        std::uint64_t others = 0;                  // files that name other creatures and are needed
        std::vector<std::string> names;            // of those creatures
        std::uint64_t left = 0;                    // notes that name others and stay out
        struct Stop { std::string what; std::uint64_t count = 0; std::vector<std::string> files; };
        std::vector<Stop> stops;
    };
    struct Told { std::string what; std::uint64_t done = 0, total = 0; };   // of the part that is at work

    PackageDesk(std::filesystem::path root, HANDLE wake);   // wake: is set when there is something new
    ~PackageDesk();                                         // stops what is at work

    bool begin_export(const std::string& id, const std::string& name);
    bool pack_to(std::filesystem::path file);               // when Ready
    bool begin_import(std::filesystem::path file);
    bool import_with(package::Differing differing);         // when Differs
    // The dialog of the system; on Windows on the thread of the desk: the window goes on drawing. What was chosen goes to pack_to or begin_import; nothing chosen changes nothing.
    void ask_place(HWND owner);
    void ask_package(HWND owner);
    void cancel();
    void close();                                           // of what is over; what is at work goes on

    bool poll();                                            // on the thread of the drawing; true: there is something new
    bool waits() const { return looker_ && looker_->running(); }
    HANDLE handle() const { return looker_->handle(); }          // to wait for, when waits()
    Step step() const { return step_; }
    bool busy() const { return step_ == Step::Looking || step_ == Step::Packing || step_ == Step::Importing; }
    bool asking() const { return asking_; }
    bool exports() const { return exports_; }
    const std::string& id() const { return id_; }
    const std::string& name() const { return name_; }
    const std::filesystem::path& file() const { return file_; }
    const Found& found() const { return found_; }
    const package::Packed& packed() const { return packed_; }
    const package::Imported& imported() const { return imported_; }
    std::uint64_t head_files() const { return head_files_; }     // of the package that is imported
    std::uint64_t head_bytes() const { return head_bytes_; }
    const std::string& why() const { return why_; }
    Told told() const;
    double seconds() const;                                      // since the part at work began

private:
    struct Shared;
    struct Asked;
    void begin(Step step);
    package::Job job() const;
    void ask(HWND owner, bool save);
    void looked(DWORD code);
    void failed(const std::string& why);
    void import_now(package::Differing differing);

    std::filesystem::path root_, scratch_, file_;
    HANDLE wake_;
    Step step_ = Step::Closed;
    bool exports_ = true, asking_ = false;
    std::string id_, name_, why_;
    Found found_;
    package::Packed packed_;
    package::Imported imported_;
    std::uint64_t head_files_ = 0, head_bytes_ = 0;
    ULONGLONG since_ = 0;
    std::shared_ptr<Shared> shared_;
    std::unique_ptr<Child> looker_;
    std::shared_ptr<Asked> asked_;   // where the dialog answers in its own time (Linux)
    std::unique_ptr<Worker> worker_;   // the last member: it ends first
};

}  // namespace catalog
