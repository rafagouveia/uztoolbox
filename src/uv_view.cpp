#include "uzasset/uv_view.hpp"
#include <windowsx.h>
#include <algorithm>
#include <limits>
#include <new>
#include <string>

namespace uzasset {
namespace {
constexpr wchar_t class_name[] = L"UzAssetUvView";
struct View : UvCanvas {
    bool panning{};
    POINT last{};
};
View* state(HWND hwnd) { return reinterpret_cast<View*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)); }
void selection_name(HWND hwnd, const View& v) {
    const std::wstring name=v.selected ? L"UV view - Selected face: "+std::to_wstring(*v.selected) : L"UV view - No selected face";
    SetWindowTextW(hwnd,name.c_str());
}
// Everything that depends on the size of the view measures it first.
void measure(HWND hwnd, View& v) { RECT r{}; GetClientRect(hwnd,&r); v.width=r.right; v.height=r.bottom; }
COLORREF colour(std::uint32_t rgb) { return RGB(rgb>>16&255,rgb>>8&255,rgb&255); }
void fit(HWND hwnd, View& v) { measure(hwnd,v); v.fit(); InvalidateRect(hwnd,nullptr,FALSE); }
void notify_selection(HWND hwnd, View& v, std::optional<std::size_t> face) {
    v.selected=face; selection_name(hwnd,v); InvalidateRect(hwnd,nullptr,FALSE);
    SendMessageW(GetParent(hwnd), WM_APP+42,
        static_cast<WPARAM>(face.value_or((std::numeric_limits<std::size_t>::max)())), reinterpret_cast<LPARAM>(hwnd));
}
void draw_face(HDC dc, const View& v, std::size_t i) {
    if (!v.drawn(i)) return;
    const auto& t=v.mesh->triangles[i];
    POINT pts[4]{};
    for (int k=0;k<3;++k) { auto p=v.screen((*t.uv)[k]); pts[k]={uv_pixel(p.x),uv_pixel(p.y)}; }
    pts[3]=pts[0]; Polyline(dc,pts,4);
}
void paint(HWND hwnd, View& v, HDC supplied=nullptr) {
    const std::wstring status=v.status();
    PAINTSTRUCT ps{}; HDC target=supplied ? supplied : BeginPaint(hwnd,&ps);
    RECT r{}; GetClientRect(hwnd,&r); measure(hwnd,v);
    if (r.right<=0 || r.bottom<=0) { if(!supplied) EndPaint(hwnd,&ps); return; }
    HDC dc=CreateCompatibleDC(target); HBITMAP bitmap=CreateCompatibleBitmap(target,r.right,r.bottom);
    if (!dc || !bitmap) { if(dc) DeleteDC(dc); if(bitmap) DeleteObject(bitmap); if(!supplied) EndPaint(hwnd,&ps); return; }
    const auto old_bitmap=SelectObject(dc,bitmap);
    HBRUSH background=CreateSolidBrush(colour(kUvGround)); FillRect(dc,&r,background); DeleteObject(background);
    if (const auto cells=uv_checker(v)) {
        HBRUSH checker[2]={CreateSolidBrush(colour(kUvChecker[0])),CreateSolidBrush(colour(kUvChecker[1]))};
        for(int y=0;y<kUvCheckerCells;++y) {
            auto sy=v.screen({cells->x,cells->y+y*cells->step}); if(sy.y < -cells->unit*cells->step) break;
            for(int x=0;x<kUvCheckerCells;++x) {
                auto a=v.screen({cells->x+x*cells->step,cells->y+y*cells->step}),b=v.screen({cells->x+(x+1)*cells->step,cells->y+(y+1)*cells->step});
                if(a.x>r.right) break;
                RECT cell{uv_pixel(a.x),uv_pixel(b.y),uv_pixel(b.x+1),uv_pixel(a.y+1)};
                FillRect(dc,&cell,checker[(x+y)&1]);
            }
        }
        DeleteObject(checker[0]); DeleteObject(checker[1]);
    }
    const auto origin=v.screen({0,0}), corner=v.screen({1,1});
    // A texture channel under the layout: the whole image stretched over tile 0 (its top row at v = 1), clipped to
    // the client area; the checker stays visible outside the tile.
    if(v.background && v.background->width && v.background->height &&
       v.background->bgra.size()==std::size_t(v.background->width)*v.background->height*4 && corner.x>origin.x && origin.y>corner.y) {
        BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=static_cast<LONG>(v.background->width); info.bmiHeader.biHeight=-static_cast<LONG>(v.background->height);
        info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
        const double left=std::clamp(origin.x,-1.0e6,1.0e6), top=std::clamp(corner.y,-1.0e6,1.0e6);
        const double width=std::clamp(corner.x-origin.x,1.0,1.0e6), height=std::clamp(origin.y-corner.y,1.0,1.0e6);
        SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,uv_pixel(left),uv_pixel(top),static_cast<int>(width),static_cast<int>(height),0,0,
                      static_cast<int>(v.background->width),static_cast<int>(v.background->height),
                      v.background->bgra.data(),&info,DIB_RGB_COLORS,SRCCOPY);
    }
    HPEN tile=CreatePen(PS_SOLID,1,colour(kUvTile)); auto old_pen=SelectObject(dc,tile);
    auto old_brush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
    Rectangle(dc,uv_pixel(origin.x),uv_pixel(corner.y),uv_pixel(corner.x),uv_pixel(origin.y));
    HPEN wire=CreatePen(PS_SOLID,1,colour(kUvWire)), defect=CreatePen(PS_SOLID,1,colour(kUvDefect));
    SelectObject(dc,wire);
    for(auto i:v.visible) if(!v.defects.contains(i)) draw_face(dc,v,i);
    SelectObject(dc,defect);
    for(auto i:v.visible) if(v.defects.contains(i)) draw_face(dc,v,i);
    HPEN selected=CreatePen(PS_SOLID,3,colour(kUvSelected)); SelectObject(dc,selected);
    if(v.mesh && v.selected && *v.selected<v.mesh->triangles.size()) draw_face(dc,v,*v.selected);
    SelectObject(dc,old_pen); SelectObject(dc,old_brush);
    DeleteObject(tile); DeleteObject(wire); DeleteObject(defect); DeleteObject(selected);
    SetBkMode(dc,TRANSPARENT); SetTextColor(dc,colour(kUvText));
    const UINT dpi=GetDpiForWindow(hwnd);
    LOGFONTW font_info{}; GetObjectW(GetStockObject(DEFAULT_GUI_FONT),sizeof(font_info),&font_info);
    font_info.lfHeight=-MulDiv(13,static_cast<int>(dpi ? dpi : 96),96);
    HFONT font=CreateFontIndirectW(&font_info);
    auto old_font=SelectObject(dc,font ? font : GetStockObject(DEFAULT_GUI_FONT));
    const int margin=MulDiv(8,static_cast<int>(dpi ? dpi : 96),96);
    RECT bar{margin,margin,r.right-margin,margin*6}; DrawTextW(dc,status.c_str(),-1,&bar,DT_LEFT|DT_WORDBREAK|DT_NOPREFIX);
    if(v.visible.empty()) { RECT empty{16,r.bottom/2-12,r.right-16,r.bottom/2+30}; DrawTextW(dc,kNoUvFaces,-1,&empty,DT_CENTER|DT_WORDBREAK); }
    if(GetFocus()==hwnd) { RECT focus{2,2,r.right-2,r.bottom-2}; DrawFocusRect(dc,&focus); }
    SelectObject(dc,old_font); if(font) DeleteObject(font);
    BitBlt(target,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
    SelectObject(dc,old_bitmap); DeleteObject(bitmap); DeleteDC(dc); if(!supplied) EndPaint(hwnd,&ps);
}
LRESULT procedure_impl(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* v=state(hwnd);
    if(message==WM_NCCREATE) {
        v=new(std::nothrow) View;
        if(!v) return FALSE;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(v)); return TRUE;
    }
    if(!v) return DefWindowProcW(hwnd,message,wp,lp);
    switch(message) {
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd,GWLP_USERDATA,0); delete v; return DefWindowProcW(hwnd,message,wp,lp);
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(hwnd,*v); return 0;
    case WM_PRINT: case WM_PRINTCLIENT: if(wp) paint(hwnd,*v,reinterpret_cast<HDC>(wp)); return 0;
    case WM_SIZE: case WM_DPICHANGED_AFTERPARENT: case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(hwnd,nullptr,FALSE); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_LBUTTONDOWN: SetFocus(hwnd); measure(hwnd,*v); notify_selection(hwnd,*v,v->pick({static_cast<double>(GET_X_LPARAM(lp)),static_cast<double>(GET_Y_LPARAM(lp))})); return 0;
    case WM_LBUTTONDBLCLK: SetFocus(hwnd); fit(hwnd,*v); return 0;
    case WM_MBUTTONDOWN: SetFocus(hwnd); v->panning=true; v->last={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; SetCapture(hwnd); return 0;
    case WM_MBUTTONUP: v->panning=false; if(GetCapture()==hwnd) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: v->panning=false; return 0;
    case WM_MOUSEMOVE:
        if(v->panning) { POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; v->pan(p.x-v->last.x,p.y-v->last.y); v->last=p; InvalidateRect(hwnd,nullptr,FALSE); } return 0;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; ScreenToClient(hwnd,&p); measure(hwnd,*v);
        v->zoom({static_cast<double>(p.x),static_cast<double>(p.y)},GET_WHEEL_DELTA_WPARAM(wp)/120.0); InvalidateRect(hwnd,nullptr,FALSE); return 0;
    }
    case WM_KEYDOWN:
        if(wp=='F' || wp==VK_HOME) { fit(hwnd,*v); return 0; }
        if(wp==VK_ESCAPE) { notify_selection(hwnd,*v,std::nullopt); return 0; }
        if(wp==VK_LEFT || wp==VK_RIGHT || wp==VK_UP || wp==VK_DOWN)
            if(const auto face=v->step(wp==VK_RIGHT || wp==VK_DOWN)) { notify_selection(hwnd,*v,*face); return 0; }
        break;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) noexcept {
    try { return procedure_impl(hwnd,message,wp,lp); }
    catch(...) {
        SetWindowTextW(hwnd,L"UV view - display unavailable");
        if(message==WM_PAINT) ValidateRect(hwnd,nullptr);
        return message==WM_NCCREATE ? FALSE : 0;
    }
}
} // namespace
HWND create_uv_view(HWND parent,int control_id) {
    WNDCLASSEXW wc{}; wc.cbSize=sizeof(wc); wc.style=CS_DBLCLKS; wc.lpfnWndProc=procedure;
    wc.hInstance=GetModuleHandleW(nullptr); wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32515)); wc.lpszClassName=class_name;
    if(!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    return CreateWindowExW(WS_EX_CLIENTEDGE,class_name,L"UV view",WS_CHILD|WS_VISIBLE|WS_TABSTOP,
        0,0,100,100,parent,reinterpret_cast<HMENU>(static_cast<INT_PTR>(control_id)),wc.hInstance,nullptr);
}
void uv_view_set_mesh(HWND hwnd,const Mesh* mesh,const InspectionReport* report) {
    if(auto* v=state(hwnd)) { measure(hwnd,*v); v->set_mesh(mesh,report); selection_name(hwnd,*v); InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_set_background(HWND hwnd,const UvBackground* background) {
    if(auto* v=state(hwnd)) { v->background=background; InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_set_material(HWND hwnd,std::optional<std::uint32_t> material) {
    if(auto* v=state(hwnd)) { measure(hwnd,*v); v->set_material(material); selection_name(hwnd,*v); InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_select_face(HWND hwnd,std::optional<std::size_t> face) {
    if(auto* v=state(hwnd)) { v->select(face); selection_name(hwnd,*v); InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_fit(HWND hwnd) { if(auto* v=state(hwnd)) fit(hwnd,*v); }
std::optional<std::size_t> uv_view_selected_face(HWND hwnd) { if(auto* v=state(hwnd)) return v->selected; return std::nullopt; }
} // namespace uzasset
