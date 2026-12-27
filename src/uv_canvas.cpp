#include "uzasset/uv_canvas.hpp"

#include <algorithm>
#include <cmath>

namespace uzasset {
namespace {
bool finite_uv(const Triangle& tri) {
    if (!tri.uv) return false;
    for (auto p : *tri.uv) if (!std::isfinite(p.x) || !std::isfinite(p.y)) return false;
    return true;
}
double cross(UvCanvas::Point a, UvCanvas::Point b, UvCanvas::Point p) { return (b.x-a.x)*(p.y-a.y)-(b.y-a.y)*(p.x-a.x); }
} // namespace

int uv_pixel(double value) { return static_cast<int>(std::clamp(value, -1000000.0, 1000000.0)); }

void UvCanvas::rebuild() {
    visible.clear(); defects.clear(); omitted = 0; limited = false;
    if (!mesh) return;
    const auto count = (std::min)(limit, mesh->triangles.size());
    limited = count < mesh->triangles.size();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& t = mesh->triangles[i];
        if (material && t.material_domain != *material) continue;
        if (finite_uv(t)) visible.push_back(i); else ++omitted;
    }
    if (report) {
        for (std::size_t i = 0; i < (std::min)(limit, report->faces.size()); ++i) {
            const auto& f = report->faces[i];
            if (!f.issues.empty()) defects.insert(f.triangle);
        }
        for (std::size_t i = 0; i < (std::min)(limit, report->overlaps.size()); ++i) {
            defects.insert(report->overlaps[i].first);
            defects.insert(report->overlaps[i].second);
        }
        limited = limited || report->overlaps.size() > limit || report->faces.size() > limit;
    }
}

UvCanvas::Point UvCanvas::screen(Vec2 p) const {
    const double x=(p.x / divisor - center_x) * scale + width*0.5 + pan_x;
    const double y=-(p.y / divisor - center_y) * scale + height*0.5 + pan_y;
    return {std::clamp(x,-1000000.0,1000000.0),std::clamp(y,-1000000.0,1000000.0)};
}

void UvCanvas::fit() {
    divisor = 1;
    for (auto i : visible) for (auto p : *mesh->triangles[i].uv)
        divisor = (std::max)({divisor, std::abs(p.x), std::abs(p.y)});
    double lo_x = 0, lo_y = 0, hi_x = 1/divisor, hi_y = 1/divisor;
    bool first = true;
    for (auto i : visible) for (auto p : *mesh->triangles[i].uv) {
        const double x = p.x/divisor, y = p.y/divisor;
        if (first) { lo_x=hi_x=x; lo_y=hi_y=y; first=false; }
        lo_x=(std::min)(lo_x,x); hi_x=(std::max)(hi_x,x);
        lo_y=(std::min)(lo_y,y); hi_y=(std::max)(hi_y,y);
    }
    center_x=lo_x*0.5+hi_x*0.5; center_y=lo_y*0.5+hi_y*0.5;
    const double span=(std::max)({hi_x-lo_x,hi_y-lo_y,1e-12});
    scale=std::clamp((std::max)(32.0, static_cast<double>((std::min)(width,height))-80)/span,1e-6,1e12);
    pan_x=pan_y=0;
}

void UvCanvas::pan(double dx, double dy) {
    pan_x=std::clamp(pan_x+dx,-1e9,1e9);
    pan_y=std::clamp(pan_y+dy,-1e9,1e9);
}

void UvCanvas::zoom(Point at, double steps) {
    const double next=std::clamp(scale*std::pow(1.2,steps),1e-6,1e12), ratio=next/scale;
    pan_x=std::clamp(at.x-width*0.5-(at.x-width*0.5-pan_x)*ratio,-1e9,1e9);
    pan_y=std::clamp(at.y-height*0.5-(at.y-height*0.5-pan_y)*ratio,-1e9,1e9);
    scale=next;
}

std::optional<std::size_t> UvCanvas::pick(Point p) const {
    for (auto it=visible.rbegin(); it!=visible.rend(); ++it) {
        const auto& uv=*mesh->triangles[*it].uv;
        auto a=screen(uv[0]), b=screen(uv[1]), c=screen(uv[2]);
        const double area=cross(a,b,c);
        if (std::abs(area)<1e-8) continue;
        const double x=cross(a,b,p), y=cross(b,c,p), z=cross(c,a,p);
        if ((x>=0 && y>=0 && z>=0) || (x<=0 && y<=0 && z<=0)) return *it;
    }
    return std::nullopt;
}

std::optional<std::size_t> UvCanvas::step(bool forward) const {
    if (visible.empty()) return std::nullopt;
    auto it=selected ? std::find(visible.begin(),visible.end(),*selected):visible.end();
    if(it==visible.end()) it=visible.begin();
    else if(forward) { if(++it==visible.end()) it=visible.begin(); }
    else { if(it==visible.begin()) it=visible.end(); --it; }
    return *it;
}

bool UvCanvas::drawn(std::size_t i) const {
    const auto& t=mesh->triangles[i];
    return finite_uv(t) && (!material || t.material_domain==*material);
}

std::wstring UvCanvas::status() const {
    std::wstring status=L"UV  |  "+std::to_wstring(visible.size())+L" faces";
    if(selected) status+=L"  |  Face "+std::to_wstring(*selected);
    if(background) status+=L"  |  "+background->label;
    if(omitted) status+=L"  |  "+std::to_wstring(omitted)+L" missing/nonfinite UV";
    if(limited) status+=L"  |  Display limited to first "+std::to_wstring(limit)+L" faces/pairs";
    if(report && !report->overlap_complete) status+=L"  |  Overlap inspection incomplete";
    return status;
}

std::optional<UvChecker> uv_checker(const UvCanvas& v) {
    const double unit=v.scale/v.divisor;
    if (!(unit>=12 && unit<=1e9 && v.divisor<=1e12)) return std::nullopt;
    const double left=v.center_x*v.divisor+(-v.width*0.5-v.pan_x)/unit;
    const double bottom=v.center_y*v.divisor+(v.pan_y-v.height*0.5)/unit;
    const double step=unit>=128 ? 0.125 : 1.0;
    return UvChecker{std::floor(left/step)*step,std::floor(bottom/step)*step,step,unit};
}

void UvCanvas::set_mesh(const Mesh* source, const InspectionReport* inspected) {
    mesh=source; report=inspected; background=nullptr; material.reset(); selected.reset();
    rebuild(); fit();
}
void UvCanvas::set_material(std::optional<std::uint32_t> only) {
    material=only;
    if(selected && mesh && material && mesh->triangles[*selected].material_domain!=*material) selected.reset();
    rebuild(); fit();
}
void UvCanvas::select(std::optional<std::size_t> face) {
    selected=(mesh && face && *face<mesh->triangles.size()) ? face : std::nullopt;
}
} // namespace uzasset
