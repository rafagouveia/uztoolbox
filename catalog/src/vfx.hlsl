// What an effect of UzVFX gets from us (vfx.cpp): how far each pixel is, and our picture with the light that the effect throws on it. An effect without a model stands on a plain grey floor.
#include "bindless.hlsli"

struct Lamp { float3 position; float radius; float3 colour; float unused; };   // metres; candela
cbuffer Seen : BLOCK(0) {
    float3 eye; float reach;          // the depth of our picture is this many metres from 0 to 1
    float3 right; float half_width;   // without perspective: metres from the middle to the side
    float3 up; float half_height;
    float3 forward; float model;      // 1: there is one
    float2 size; float lamps; float floor_radius;
    float3 middle; float unused;      // of the floor
    float4 behind;                    // the colour where nothing is
    Lamp lamp[8];
};
BOUND Texture2D picture SLOT(0);
BOUND Texture2DMS<float, 4> depths SLOT(1);
BOUND Texture2D<float> away SLOT(2);

float4 VSVfx(uint id : SV_VertexID) : SV_Position { return float4(float2(id & 1, id >> 1) * float2(2, -2) + float2(-1, 1), 0, 1); }

float3 origin(float2 at) {
    const float2 p = (at / size * 2 - 1) * float2(half_width, -half_height);
    return eye + right * p.x + up * p.y;
}

// Metres from the eye, 0 where nothing is.
float PSVfxDepth(float4 at : SV_Position) : SV_Target {
    if (model > 0) {
        float near = 1;
        for (int i = 0; i < 4; ++i) near = min(near, depths.Load(int2(at.xy), i));
        return near < 1 ? near * reach : 0;
    }
    if (forward.y > -.001) return 0;   // from below there is no floor
    const float3 from = origin(at.xy);
    const float metres = (middle.y - from.y) / forward.y;
    const float3 there = from + forward * metres - middle;
    return metres > 0 && dot(there.xz, there.xz) < floor_radius * floor_radius ? metres : 0;
}

float straight(float v) { return v <= .04045 ? v / 12.92 : pow(abs(v + .055) / 1.055, 2.4); }
float3 straight(float3 v) { return float3(straight(v.r), straight(v.g), straight(v.b)); }
float screen(float v) { return v <= .0031308 ? v * 12.92 : 1.055 * pow(abs(v), 1 / 2.4) - .055; }

float3 place(int2 at, float metres) { return origin(at + .5) + forward * metres; }

// The way the surface faces, out of its neighbours: of the two on each side the one that lies nearer to it.
float3 facing(int2 at, float metres) {
    const int2 last = int2(size) - 1;
    float3 across[2];
    for (int axis = 0; axis < 2; ++axis) {
        const int2 one = axis ? int2(0, 1) : int2(1, 0);
        const float before = away.Load(int3(max(at - one, 0), 0)), after = away.Load(int3(min(at + one, last), 0));
        const float3 here = place(at, metres);
        across[axis] = after > 0 && (before <= 0 || abs(after - metres) < abs(before - metres)) ? place(at + one, after) - here : here - place(at - one, before > 0 ? before : metres);
    }
    const float3 n = cross(across[1], across[0]);
    const float3 to_eye = normalize(n + forward * -1e-9);
    return dot(to_eye, forward) > 0 ? -to_eye : to_eye;
}

float3 thrown(float3 position, float3 normal) {
    float3 light = 0;
    for (int i = 0; i < (int)lamps; ++i) {
        const float3 to = lamp[i].position - position;
        const float far = max(dot(to, to), .001), part = dot(to, to) / (lamp[i].radius * lamp[i].radius), window = saturate(1 - part * part);
        light += lamp[i].colour * (saturate(dot(normal, normalize(to))) * window * window / (far * 3.14159));   // as UzVFX does it
    }
    return light;
}

// Plain and grey, for dark smoke and blood to be seen on it as well as fire; faint lines a metre apart say how large things are.
float3 ground(float3 p) {
    const float2 to_line = abs(frac(p.xz + .5) - .5);
    const float pixel = half_height * 2 / size.y / max(-forward.y, .2), near = 1 - smoothstep(.004, .008 + pixel, min(to_line.x, to_line.y));
    return .19 * (1 - .22 * near * saturate(.06 / pixel)) * float3(1, 1, 1.02);
}

float4 PSVfxPicture(float4 at : SV_Position) : SV_Target {
    const int3 pixel = int3(at.xy, 0);
    const float metres = away.Load(pixel);
    if (model > 0) {
        const float4 seen = picture.Load(pixel);
        if (metres <= 0 || lamps < 1) return seen;
        const float3 light = thrown(place(pixel.xy, metres), facing(pixel.xy, metres));
        if (all(light < .0005)) return seen;   // the same value, not one that was turned twice
        const float3 before = straight(seen.rgb), sum = before + before * light * (1 - before);   // never whiter than white
        return float4(screen(sum.r), screen(sum.g), screen(sum.b), seen.a);
    }
    const float3 nothing = straight(behind.rgb);
    if (metres <= 0) return behind;
    const float3 there = place(pixel.xy, metres);
    const float3 lit = ground(there) * (.62 + thrown(there, float3(0, 1, 0)));
    const float3 sum = lerp(lit, nothing, smoothstep(.35, 1, length(there.xz - middle.xz) / floor_radius));
    return float4(screen(saturate(sum.r)), screen(saturate(sum.g)), screen(saturate(sum.b)), 1);
}
