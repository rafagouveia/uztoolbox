// A portrait as a photographer lights it: large soft panels, strips behind the shoulders and a dim surround. Each is taken apart into many small lamps; every one of them has a shadow of its own, and what
// they give is added up in linear light, round by round: a round has some lamps of every panel and is as bright as all of them together, so a picture that moves can do with one round and gets softer, not
// brighter, when it stands still. So shadows are soft, softer the farther away what throws them, corners are dark by themselves, and what shines mirrors the whole panel. The tone curve and the
// background come last. A way of its own: Renderer::draw() without a studio does not know of it.
#include "renderer_tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadowSize = 2048;
constexpr gpu::Blend more_{true, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add};

XMFLOAT3 three(const nlohmann::json& j) { return {j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()}; }
// Even over a square however many there are (the R2 sequence of Roberts), and never on a grid.
XMFLOAT2 even(int i) {
    double whole;
    return {static_cast<float>(std::modf(.5 + .7548776662466927 * (i + 1), &whole)), static_cast<float>(std::modf(.5 + .5698402909980532 * (i + 1), &whole))};
}

}  // namespace

Studio read_studio(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("no such studio: " + file.string());
    const auto told = nlohmann::json::parse(in);
    Studio s;
    s.exposure = told.value("exposure", s.exposure);
    s.hue = told.value("hue", s.hue);
    s.flesh = std::clamp(told.value("flesh", s.flesh), .1f, 4.f);
    s.round = told.value("round", s.round);
    s.window = told.value("window", s.window);
    if (told.contains("bands")) s.bands = three(told["bands"]);
    s.around = told.value("around", s.around);
    s.sheen = told.value("sheen", s.sheen);
    s.blunt = told.value("blunt", s.blunt);
    s.rounds = std::clamp(told.value("rounds", s.rounds), 1, 256);
    if (told.contains("middle")) s.middle = three(told["middle"]);
    if (told.contains("edge")) s.edge = three(told["edge"]);
    if (told.contains("thin")) for (const auto& [name, much] : told["thin"].items()) s.thin.emplace_back(name, much.get<float>());
    for (const auto& l : told.at("lamps")) {
        Studio::Lamp lamp;
        lamp.whole = l.value("all", false);
        if (!lamp.whole) {
            lamp.at = three(l.at("at"));
            lamp.half = {l.at("half").at(0).get<float>(), l.at("half").at(1).get<float>()};
        }
        lamp.power = l.at("power").get<float>();
        lamp.count = l.at("count").get<int>();
        if (l.contains("colour")) lamp.colour = three(l["colour"]);
        lamp.shine = l.value("shine", lamp.shine);
        lamp.hair = l.value("hair", lamp.hair);
        lamp.rest = l.value("rest", lamp.rest);
        lamp.low = std::clamp(l.value("low", lamp.low), -1.f, .9f);
        lamp.blunt = l.value("blunt", lamp.whole ? .2f : 0.f);
        if (lamp.count < 1 || lamp.count > 64 || lamp.power < 0) throw std::runtime_error("a lamp of the studio that cannot be");
        s.lamps.push_back(lamp);
    }
    if (s.lamps.empty()) throw std::runtime_error("a studio without a lamp");
    return s;
}

gpu::View* Renderer::draw_studio(const View& view, int width, int height) {
    if (!portrait_) portrait_ = std::make_unique<Portrait>();
    auto& p = *portrait_;
    auto& canvas = p.canvas;
    if (canvas.width != width || canvas.height != height) {
        canvas = {};
        p.rounds = 0;
        canvas.color = target(width, height, gpu::Format::RGBA16Float, kSamples);
        auto d = picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the depth of the portrait");
        d.sampleCount = kSamples;
        canvas.depth = device_->texture(d);
        canvas.dsv = device_->view(canvas.depth, gpu::Usage::DepthStencil);
        canvas.shown = target(width, height, gpu::Format::RGBA16Float);
        canvas.width = width;
        canvas.height = height;
        p.sum = target(width, height, gpu::Format::RGBA16Float);
        p.shown = target(width, height, gpu::Format::RGBA8Unorm);
    }
    context_->constants(0, {frame_, object_});
    pose(view);
    shadow_key_.w = -1;   // the shadow of the every-day studio is gone after this

    const auto& box = shown_box(view);
    const float radius = std::max({box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z, 1e-3f}) / 2;
    const XMVECTOR centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2, seen = XMLoadFloat3(&view.camera.target);
    const float reach = radius * 6 + XMVectorGetX(XMVector3Length(seen - centre)), aspect = static_cast<float>(width) / height, half = view.camera.extent(aspect);
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back);
    const XMMATRIX camera = XMMatrixLookToRH(seen + toward * reach, -toward, to_world(view.camera, 0, 1, 0)) * XMMatrixOrthographicRH(half * 2 * aspect, half * 2, 0, reach * 2);
    // the shadow map lies round what the picture shows: the closer it looks, the finer the shadows are
    const float across = std::min(radius * 2.6f, 2 * (half * std::hypot(aspect, 1.f) + .4f * radius));
    const XMVECTOR middle = across < radius * 2.6f ? seen : centre;
    const bool under = spreads(view);
    const float nothing[4] = {};
    context_->no_targets();
    if (!p.seen || !(*p.seen == view) || p.changed != studio_changed) p.rounds = 0;   // something moved: from the beginning
    if (p.rounds == 0) context_->clear(p.sum.rtv, nothing);
    p.seen = view;
    p.changed = studio_changed;
    int all = 0;
    for (const auto& l : studio->lamps) all += l.count;
    int at = 0;   // of the lamps of this round
    const auto one = [&](const XMVECTOR& way, float strength, const XMFLOAT3& colour, float share, float round, float shine, float blunt, float hair, float rest, float window) {   // one small lamp, or the light that comes from everywhere (strength 0)
        FrameData f{};
        XMFLOAT4X4 light;
        const XMVECTOR up = std::abs(XMVectorGetX(XMVector3Dot(way, to_world(view.camera, 0, 1, 0)))) > .95f ? to_world(view.camera, 1, 0, 0) : to_world(view.camera, 0, 1, 0);
        XMStoreFloat4x4(&light, XMMatrixLookToRH(middle + way * radius * 4, -way, up) * XMMatrixOrthographicRH(across, across, radius * .1f, radius * 8));
        context_->no_resources(6, 1);
        context_->no_resources(24, 1);
        context_->depth(depth_on_);
        context_->blend(opaque_);
        f.view_proj = light;
        f.shadow_texel = 1.f / kShadowSize;
        context_->write(frame_, &f, sizeof f);
        context_->targets(nullptr, shadow_dsv_);
        context_->clear_depth(shadow_dsv_);
        context_->viewport(kShadowSize, kShadowSize);
        draw_model(PassShadow, view);
        if (under) {
            thin_map();
            context_->targets(nullptr, thin_dsv_);
            context_->clear_depth(thin_dsv_);
            context_->pixel_shader(nullptr);
            draw_model(PassThin, view);
        }
        const auto jitter = even(p.rounds * (all + 1) + at);
        XMStoreFloat4x4(&f.view_proj, camera * XMMatrixTranslation((jitter.x - .5f) * 2 / width, (jitter.y - .5f) * 2 / height, 0));
        f.light = light;
        XMStoreFloat3(&f.key_dir, way);
        f.key = strength * rest;
        f.view_dir = back;
        f.sky = round;
        f.floor_fill = round * .7f;
        f.normal_bias = across / kShadowSize * 1.2f;
        f.shadow_bias = -.0012f / (radius * 7.9f);   // 1.2 mm
        f.gather = {1, studio->sheen * shine, blunt * blunt, shine};
        f.lamp = {round > 0 ? 1.f : 0.f, window, strength * hair, studio->round};
        f.bands = {studio->bands.x, studio->bands.y, studio->bands.z, 0};
        if (under) f.skin_spread = {half * 2 / height, XMVectorGetX(XMVector3Dot(seen, toward)), studio->flesh, 0};
        context_->write(frame_, &f, sizeof f);
        if (under) draw_under(view, canvas, width, height, shadow_srv_);
        context_->viewport(width, height);
        context_->targets(canvas.color.rtv, canvas.dsv);
        context_->clear(canvas.color.rtv, nothing);
        context_->clear_depth(canvas.dsv);
        if (under) context_->resources(23, {canvas.under.srv});
        context_->blend(opaque_);
        context_->depth(depth_on_);
        context_->pixel_shader(ps_lit_);
        context_->resources(6, {shadow_srv_});
        draw_model(PassLit, view);
        draw_blended(view);
        context_->no_resources(0, 8);
        context_->no_targets();
        context_->resolve(canvas.shown.texture, canvas.color.texture);
        ObjectData o;
        o.line = {colour.x, colour.y, colour.z, share};
        context_->write(object_, &o, sizeof o);
        fill(ps_gather_, p.sum, canvas.shown.srv, width, height, more_);
        context_->flush();
        ++at;
    };
    const float share = 1.f / (all + 1);
    for (int left = studio_step > 0 ? studio_step : studio->rounds; left > 0 && p.rounds < studio->rounds; --left, ++p.rounds) {
        at = 0;
        for (const auto& l : studio->lamps) {
            const XMVECTOR to = XMVector3Normalize(XMLoadFloat3(&l.at)), right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), to)), high = XMVector3Cross(to, right);
            for (int i = 0; i < l.count; ++i) {
                const auto u = even(p.rounds * l.count + i);
                XMFLOAT3 d;
                if (l.whole) {   // from everywhere alike
                    const float y = 1 - (1 - l.low) * u.x, r = std::sqrt(std::max(0.f, 1 - y * y)), a = 2 * XM_PI * u.y;
                    d = {r * std::cos(a), y, r * std::sin(a)};
                } else {
                    XMStoreFloat3(&d, XMVector3Normalize(to + right * std::tan((u.x * 2 - 1) * l.half.x * XM_PI / 180) + high * std::tan((u.y * 2 - 1) * l.half.y * XM_PI / 180)));
                }
                one(XMVector3Normalize(to_world(view.camera, d.x, d.y, d.z)), l.power / l.count, l.colour, share, 0, l.shine, std::max(l.blunt, studio->blunt), l.hair, l.rest, &l == &studio->lamps.front() ? studio->window : 0);
            }
        }
        one(XMVector3Normalize(to_world(view.camera, 0, 1, .2f)), 0, {1, 1, 1}, share, std::max(studio->around, 1e-6f), 0, studio->blunt, 1, 1, 0);
    }

    ObjectData o;   // as PSPortrait reads it
    o.color = {studio->middle.x, studio->middle.y, studio->middle.z, studio->exposure};
    o.emissive = studio->edge;
    o.line = {static_cast<float>(width), static_cast<float>(height), studio->hue, 1.f / static_cast<float>(p.rounds)};
    context_->write(object_, &o, sizeof o);
    fill(ps_portrait_, p.shown, p.sum.srv, width, height);
    context_->no_targets();
    shown_ = p.shown.texture;
    return p.shown.srv;
}

}  // namespace catalog
