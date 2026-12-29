#pragma once

#include <cstdint>
#include <future>
#include <system_error>
#include <utility>

namespace uzasset {

// Starts fn on its own thread beside the caller, who reads the result with get(). With a `threads` cap (not 0), or when
// the system has no thread to give, fn runs inside get() instead; the result is the same.
template <class Function>
auto beside(std::uint32_t threads, Function fn) {
    if (threads == 0) {
        try {
            return std::async(std::launch::async, fn);
        } catch (const std::system_error&) {
        }
    }
    return std::async(std::launch::deferred, std::move(fn));
}

} // namespace uzasset
