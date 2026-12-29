#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "uzasset/uv_canvas.hpp"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace uzasset {
// Borrowed inputs must remain alive and unchanged until the next set_mesh call.
// All calls belong to the window UI thread. User selection sends WM_APP+42 to
// the parent, with the source triangle index (or SIZE_MAX) in wParam.
HWND create_uv_view(HWND parent, int control_id);
void uv_view_set_mesh(HWND, const Mesh*, const InspectionReport*);
void uv_view_set_material(HWND, std::optional<std::uint32_t>);
void uv_view_select_face(HWND, std::optional<std::size_t>);
// nullptr restores the checker. The background is cleared by set_mesh.
void uv_view_set_background(HWND, const UvBackground*);
void uv_view_fit(HWND);
std::optional<std::size_t> uv_view_selected_face(HWND);
} // namespace uzasset
