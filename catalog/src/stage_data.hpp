// What stage.cpp and stage_light.cpp both tell the shaders of stage.hlsl.
#pragma once
#include "stage.hpp"

#include <DirectXPackedVector.h>

#include <stdexcept>

namespace catalog {

inline constexpr int kSamples = 4, kVertex = 40, kPart = 64;
inline constexpr float kFrame = 36, kClosest = .25f;   // millimetres; metres
inline constexpr const char* kKinds[] = {"model", "prop", "rock basalt", "rock stone", "crust", "melt", "standin", "ember", "ash"};   // as in stage.hlsl

struct FrameData {
    DirectX::XMFLOAT4X4 view_proj;
    DirectX::XMFLOAT3 eye; float fog;
    DirectX::XMFLOAT3 fog_colour; float round_mips;
    DirectX::XMFLOAT4 matt[9], steep, lens, finish, cube, melt_edge;
    DirectX::XMFLOAT4 zenith, horizon, ground;   // the sky by day; zenith.w 0: there is none
};
struct DrawData { unsigned kind = 0, first = 0, live = 0; float share = 1; DirectX::XMFLOAT4 size{}; int chosen = 0; float cutoff = 0, even = 0, pad = 0; };

inline void put_sky(FrameData& f, const Set& set) {
    if (!set.live || !set.live->day) return;
    const auto& d = *set.live->day;
    f.zenith = {d.zenith.x, d.zenith.y, d.zenith.z, 1};
    f.horizon = {d.horizon.x, d.horizon.y, d.horizon.z, 0};
    f.ground = {d.ground.x, d.ground.y, d.ground.z, 0};
}

inline constexpr gpu::Raster both_sides_{.cullMode = gpu::RHICullMode::None};
inline constexpr gpu::Blend added_{true, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::Zero, gpu::RHIBlendOp::Add};
inline constexpr gpu::Blend opaque_{};
inline constexpr gpu::Depth depth_on_{}, depth_off_{.depthEnable = false, .depthWrite = false};

inline uz::RHITextureDesc picture_of(int width, int height, gpu::Format format, gpu::Usage usage, const char* name) {
    return {.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .format = format, .usage = usage, .debugName = name};
}

}  // namespace catalog
