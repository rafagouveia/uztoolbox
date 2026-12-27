#include "uzasset/cli_support.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include "uzasset/posix.hpp"
#endif

#include <algorithm>
#include <stdexcept>

namespace uzasset::cli {

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
#ifdef _WIN32
    const auto length = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                                        nullptr, 0, nullptr, nullptr);
    if (!size) throw std::runtime_error("Invalid Unicode argument");
    std::string out(static_cast<std::size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                            out.data(), size, nullptr, nullptr))
        throw std::runtime_error("Cannot encode argument as UTF-8");
    return out;
#else
    const auto out = std::filesystem::path(text).u8string(); // throws on a character that is not Unicode
    return {reinterpret_cast<const char*>(out.data()), out.size()};
#endif
}

void publish_report(const std::filesystem::path& output, const std::string& bytes) {
    const auto absolute = std::filesystem::absolute(output);
    if (std::filesystem::exists(absolute))
        throw std::runtime_error("Output already exists; existing files are never overwritten");
#ifdef _WIN32
    const auto temporary = absolute.wstring() + L".uzasset-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create report staging file");
    try {
        std::size_t offset{};
        while (offset < bytes.size()) {
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
            DWORD written{};
            if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written == 0)
                throw std::runtime_error("Cannot write report staging file");
            offset += written;
        }
        if (!FlushFileBuffers(file)) throw std::runtime_error("Cannot flush report staging file");
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        // No REPLACE_EXISTING: a concurrent writer cannot be overwritten either.
        if (!MoveFileExW(temporary.c_str(), absolute.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot publish report; output may already exist");
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        DeleteFileW(temporary.c_str());
        throw;
    }
#else
    const auto temporary = posix::staging_path(absolute);
    posix::write_new_file(temporary, bytes.data(), bytes.size(), "report staging file");
    if (!posix::move_no_replace(temporary, absolute)) {
        std::filesystem::remove(temporary);
        throw std::runtime_error("Cannot publish report; output may already exist");
    }
#endif
}


} // namespace uzasset::cli
