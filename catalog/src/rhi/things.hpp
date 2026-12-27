// What all backends share: a list of things by handle, and which parts of a texture a view shows.
#pragma once
#include "rhi.hpp"

#include <deque>
#include <mutex>
#include <stdexcept>

namespace uz {

constexpr bool IsDepth(RHIFormat f) { return f == RHIFormat::D16Unorm || f == RHIFormat::D32Float; }
struct Range { uint32_t mip, mips, slice, slices; };
inline Range RangeOf(const RHITextureDesc& t, const RHIViewDesc& v) {
    const uint32_t layers = t.is3D ? 1 : t.depthOrArraySize;
    return {v.mipLevel, v.mipLevels ? uint32_t{v.mipLevels} : uint32_t{t.mipLevels} - v.mipLevel, v.arraySlice, v.arraySize ? uint32_t{v.arraySize} : layers - v.arraySlice};
}

template <class T, class Handle> class Pool {   // by any thread; a place never moves
public:
    Handle Add(T&& thing) {
        const std::lock_guard hold(lock_);
        uint32_t at;
        if (free_.empty()) {
            at = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
        } else { at = free_.back(); free_.pop_back(); }
        slots_[at].thing = std::move(thing);
        slots_[at].used = true;
        return {at, slots_[at].generation};
    }
    T& operator[](Handle h) {
        const std::lock_guard hold(lock_);
        if (h.index >= slots_.size() || slots_[h.index].generation != h.generation || !slots_[h.index].used) throw std::logic_error("the graphics interface was given something that is gone");
        return slots_[h.index].thing;
    }
    T Take(Handle h) {
        T& at = (*this)[h];
        const std::lock_guard hold(lock_);
        T out = std::move(at);
        at = T{};
        ++slots_[h.index].generation;
        slots_[h.index].used = false;
        free_.push_back(h.index);
        return out;
    }

private:
    struct Slot { T thing{}; uint32_t generation = 1; bool used = false; };
    std::mutex lock_;
    std::deque<Slot> slots_;
    std::vector<uint32_t> free_;
};

inline std::string NoMemory(const char* name) { return std::string("no memory for ") + name; }

}  // namespace uz
