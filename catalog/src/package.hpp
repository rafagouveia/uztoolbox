// A creature with all its originals in one file (.uzpack), to be taken into the catalogue of another computer.
//
// The file: 64 bytes at the start (magic, version, length of the file, place, sizes of the head), the blocks, and the head last: JSON under
// zstd with the list of files, their SHA-256, what they are made of, and the entry of the catalogue. Equal content lies in it once.
// A file is either one blob, or it is put together again from parts ("made"): a .uzp from the pictures and meshes that lie beside it, a .glb
// from its images and the rest. Every such file is made once at packing and compared; one that does not come back byte for byte is kept whole.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace catalog::package {

struct Job {
    unsigned threads = 6;
    std::function<void(const char* what, std::uint64_t done, std::uint64_t total)> progress;   // from any thread, one at a time
    const std::atomic<bool>* cancel = nullptr;
};

// What the list of Pipeline/package/choose.py holds: root, id, name, files [{path, why}], entry, groups, preview, tools.
struct Packed {
    std::uint64_t files = 0, bytes = 0, size = 0;            // in the package, before, after
    std::uint64_t same_files = 0, same_bytes = 0;            // files whose content was there already
    std::uint64_t made_files = 0, made_bytes = 0, whole = 0; // put together from parts; tried and kept whole
};
Packed pack(const nlohmann::json& list, const std::filesystem::path& out, const Job& job = {});

nlohmann::json read(const std::filesystem::path& file);                                            // the head alone; everything in it has been checked to be inside its bounds
std::string content(const std::filesystem::path& file, const std::string& path);                   // one file out of it, such as the preview
void check(const std::filesystem::path& file, const Job& job = {});                                // every file is made and compared with its SHA-256; nothing is written

enum class Differing { Stop, Keep, Replace };   // a file that is there with other content: nothing is imported, ours stays, or it is moved to Temp/before-import of the creature
struct Imported {
    std::uint64_t written = 0, same = 0;
    std::vector<std::string> differing;         // with Stop nothing was written when this is not empty
    bool listed = false;                        // the entry of the catalogue was written
};
Imported unpack(const std::filesystem::path& file, const std::filesystem::path& root, Differing differing = Differing::Stop, const Job& job = {});

bool safe(const std::string& path);                                                                // relative, with /, without .. and without names that Windows reads as something else
std::string sha256(const void* data, std::size_t size);
void seal(const std::filesystem::path& file, std::uint64_t end, const nlohmann::json& head);        // writes the head behind the blocks, that end there

}
