// ============================================================================
//  OBLIVION Engine - Editor UI replica
//  Dear ImGui (1.90 or newer) + Win32 + DirectX 11, Visual Studio 2019/2022
//
//  SETUP (once):
//   1. New project: "Empty Project" (C++), x64. Add this main.cpp.
//   2. Download Dear ImGui (github.com/ocornut/imgui) and add to the project:
//        imgui.cpp  imgui_draw.cpp  imgui_tables.cpp  imgui_widgets.cpp
//      (imgui_impl_win32.cpp and imgui_impl_dx11.cpp are compiled automatically from the
//       bottom of this file, so do NOT add them to the project - see the last lines.)
//   3. Project > Properties > C/C++ > General > Additional Include Directories:
//        <imgui folder>;<imgui folder>\backends
//   4. C++ Language Standard: C++17.  Build x64 Debug/Release and run.
//   5. Keep these three files in the SAME folder as main.cpp (nothing to add to the project,
//      they are included from here):  OblivionMath.h  OblivionWorld.h  OblivionRenderer.h
//
//  VIEWPORT CONTROLS:  hold RIGHT mouse button in the Scene tab: look around, W A S D move, Q / E down / up,
//                      Shift = faster, mouse wheel = camera speed.   F3 = render statistics,
//                      F4 = open-world demo (terrain + forest, generated the first time you press it).
//
//  The layout is authored in a 1672 x 941 "design space" (the screenshot).
//  Panels are anchored left/right/top/bottom, so the editor resizes with the
//  window.  Icons are drawn with primitives (no icon font needed).
//  The centre viewport is intentionally empty: see DrawViewportContent().
// ============================================================================
#define IMGUI_DEFINE_MATH_OPERATORS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include "OblivionCamera.h"
#include "OblivionPhysics.h"
#include "OblivionPhysicsRuntime.h"
#include "OblivionSceneCollision.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
#define OBLIVION_COMPILE_IMGUI_BACKENDS 1

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "OblivionPicking.h"
#include "OblivionGpuAdapter.h"
#include "OblivionBenchmarkStats.h"
#include "OblivionBenchmarkMemory.h"
#include "Renderer.h"      // renderer (OblivionMath.h + OblivionWorld.h are included by it)
#include "OblivionScene.h"
#include "OblivionStressAssets.h"
#include "OblivionEnvironmentReview.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "Psapi.lib")
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#pragma comment(lib, "Pdh.lib")
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ----------------------------------------------------------------------------
//  Colours
// ----------------------------------------------------------------------------
namespace K
{
    static const ImU32 Bg = IM_COL32(11, 13, 18, 255);
    static const ImU32 TopBg = IM_COL32(14, 16, 23, 255);
    static const ImU32 TopLine = IM_COL32(27, 31, 44, 255);
    static const ImU32 Panel = IM_COL32(17, 19, 27, 255);
    static const ImU32 Head = IM_COL32(23, 26, 38, 255);
    static const ImU32 Border = IM_COL32(36, 41, 57, 255);
    static const ImU32 TabOn = IM_COL32(30, 34, 51, 255);
    static const ImU32 Text = IM_COL32(217, 221, 234, 255);
    static const ImU32 TextHi = IM_COL32(240, 242, 248, 255);
    static const ImU32 Dim = IM_COL32(137, 144, 165, 255);
    static const ImU32 TabOff = IM_COL32(180, 186, 204, 255);
    static const ImU32 Label = IM_COL32(169, 175, 192, 255);
    static const ImU32 AxisDim = IM_COL32(95, 102, 121, 255);
    static const ImU32 Field = IM_COL32(23, 26, 35, 255);
    static const ImU32 Blue = IM_COL32(59, 155, 245, 255);
    static const ImU32 Select = IM_COL32(22, 42, 82, 255);
    static const ImU32 Hover = IM_COL32(255, 255, 255, 12);
    static const ImU32 Icon = IM_COL32(201, 206, 219, 255);
    static const ImU32 Gold = IM_COL32(226, 170, 62, 255);
    static const ImU32 Green = IM_COL32(43, 224, 97, 255);
    static const ImU32 Purple = IM_COL32(124, 58, 237, 255);
}

// ----------------------------------------------------------------------------
//  Fonts (Segoe UI from the Windows Fonts folder; falls back to ImGui default)
// ----------------------------------------------------------------------------
struct Fn { ImFont* f; float s; };
static Fn R125, R13, R14, SB125, SB135, SB14, SB15, SB20, SB25, SB30, SB40;
static ImFont* s_fallbackFont = nullptr;
// Monitor DPI scale (96 dpi => 1.0, 120 dpi => 1.25, 144 dpi => 1.5). Fonts are baked
// at 96-dpi point size times this so text is 1:1 crisp instead of texture-upscaled.
static float g_uiDpiScale = 1.0f;

// Bake one font at (96-dpi point size * g_uiDpiScale). fn.s stores the *actual baked*
// size, which is what CalcTextSizeA/AddText/PushFont use to select the glyph table.
static Fn LoadFont(const char* file, float pt96)
{
    const float size = pt96 * g_uiDpiScale;
    ImGuiIO& io = ImGui::GetIO();
    char win[MAX_PATH] = {}, path[MAX_PATH * 2] = {};
    GetWindowsDirectoryA(win, MAX_PATH);
    snprintf(path, sizeof(path), "%s\\Fonts\\%s", win, file);
    ImFont* f = io.Fonts->AddFontFromFileTTF(path, size);
    if (!f)
    {
        if (!s_fallbackFont) s_fallbackFont = io.Fonts->AddFontDefault();
        f = s_fallbackFont;
    }
    return Fn{ f, size };
}

static void LoadAllFonts()
{
    ImGui::GetIO().Fonts->ClearFonts();
    s_fallbackFont = nullptr;   // rebaked with the new scale

    // Default UI face is Semibold (heavier than Regular) so the interface does not
    // look thin. At 96 dpi that is 14pt bold => 17.5px at 125% scaling, crisp.
    R14 = LoadFont("seguisb.ttf", 14.0f);    // first font = default font
    R125 = LoadFont("seguisb.ttf", 12.5f);
    R13 = LoadFont("seguisb.ttf", 13.0f);
    SB125 = LoadFont("seguisb.ttf", 12.5f);
    SB135 = LoadFont("seguisb.ttf", 13.5f);
    SB14 = LoadFont("seguisb.ttf", 14.0f);
    SB15 = LoadFont("seguisb.ttf", 15.0f);
    SB20 = LoadFont("seguisb.ttf", 20.0f);
    SB25 = LoadFont("seguisb.ttf", 25.0f);
    SB30 = LoadFont("seguisb.ttf", 30.0f);
    SB40 = LoadFont("seguisb.ttf", 40.0f);
    ImGui::GetIO().FontDefault = R14.f;
}

// ----------------------------------------------------------------------------
//  Text helpers.  Positions are (left, vertical-centre).
// ----------------------------------------------------------------------------
static float TW(const Fn& fn, const char* t) { return fn.f->CalcTextSizeA(fn.s, FLT_MAX, 0.0f, t).x; }

static void Txt(ImDrawList* dl, const Fn& fn, ImVec2 p, ImU32 col, const char* t)
{
    dl->AddText(fn.f, fn.s, ImVec2(ImFloor(p.x + 0.5f), ImFloor(p.y - fn.s * 0.5f + 0.5f)), col, t);
}

// Draws text stretched to an exact pixel width by distributing letter-spacing.
static void TextFit(ImDrawList* dl, const Fn& fn, float x, float cy, float width, const char* t, ImU32 col)
{
    const int n = (int)strlen(t);
    const float sum = TW(fn, t);
    const float sp = n > 1 ? (width - sum) / (float)(n - 1) : 0.0f;
    const float y = ImFloor(cy - fn.s * 0.5f + 0.5f);
    for (int i = 0; i < n; ++i)
    {
        char ch[2] = { t[i], 0 };
        dl->AddText(fn.f, fn.s, ImVec2(ImFloor(x + 0.5f), y), col, ch);
        x += TW(fn, ch) + sp;
    }
}

static bool ContainsNoCase(const char* hay, const char* needle)
{
    const size_t n = strlen(needle), h = strlen(hay);
    if (n > h) return false;
    for (size_t i = 0; i + n <= h; ++i)
    {
        size_t j = 0;
        while (j < n && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j])) ++j;
        if (j == n) return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
//  Icons (all drawn with the draw list)
// ----------------------------------------------------------------------------
static void Poly(ImDrawList* dl, ImVec2 c, float s, std::initializer_list<ImVec2> pts, ImU32 col, bool closed, float th)
{
    std::vector<ImVec2> v;
    v.reserve(pts.size());
    for (const ImVec2& p : pts) v.push_back(ImVec2(c.x + (p.x - 10.0f) * s, c.y + (p.y - 10.0f) * s));
    dl->AddPolyline(v.data(), (int)v.size(), col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, th);
}

static void IcoX(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th = 1.4f)
{
    dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, th);
    dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), col, th);
}

static void IcoChev(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool down)
{
    ImVec2 p[3];
    if (down) { p[0] = ImVec2(c.x - r, c.y - r * 0.5f); p[1] = ImVec2(c.x, c.y + r * 0.5f); p[2] = ImVec2(c.x + r, c.y - r * 0.5f); }
    else { p[0] = ImVec2(c.x - r * 0.5f, c.y - r); p[1] = ImVec2(c.x + r * 0.5f, c.y); p[2] = ImVec2(c.x - r * 0.5f, c.y + r); }
    dl->AddPolyline(p, 3, col, ImDrawFlags_None, 1.5f);
}

static void IcoCube(ImDrawList* dl, ImVec2 c, float r, ImU32 col, bool fill)
{
    const float k = 0.866f;
    ImVec2 h[6] = { ImVec2(c.x, c.y - r), ImVec2(c.x + k * r, c.y - r * 0.5f), ImVec2(c.x + k * r, c.y + r * 0.5f),
                    ImVec2(c.x, c.y + r), ImVec2(c.x - k * r, c.y + r * 0.5f), ImVec2(c.x - k * r, c.y - r * 0.5f) };
    if (fill) dl->AddConvexPolyFilled(h, 6, (col & 0x00FFFFFF) | (70u << 24));
    dl->AddPolyline(h, 6, col, ImDrawFlags_Closed, 1.4f);
    dl->AddLine(h[5], c, col, 1.2f);
    dl->AddLine(h[1], c, col, 1.2f);
    dl->AddLine(h[3], c, col, 1.2f);
}

static void IcoFolder(ImDrawList* dl, ImVec2 c, float w, ImU32 col)
{
    const float x0 = c.x - w * 0.5f, x1 = c.x + w * 0.5f, y0 = c.y - w * 0.30f, y1 = c.y + w * 0.38f;
    dl->AddRectFilled(ImVec2(x0, y0 - 2.5f), ImVec2(x0 + w * 0.45f, y0 + 3.0f), col, 1.5f);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col, 2.0f);
    dl->AddRectFilled(ImVec2(x0 + 1.5f, y0 + 3.5f), ImVec2(x1 - 1.5f, y1 - 1.5f), IM_COL32(255, 255, 255, 38), 1.5f);
}

static void IcoSun(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddCircleFilled(c, 3.6f, col, 16);
    for (int i = 0; i < 8; ++i)
    {
        const float a = i * 0.785398f;
        dl->AddLine(ImVec2(c.x + cosf(a) * 5.6f, c.y + sinf(a) * 5.6f), ImVec2(c.x + cosf(a) * 8.0f, c.y + sinf(a) * 8.0f), col, 1.5f);
    }
}

static void IcoSearch(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddCircle(ImVec2(c.x - 1.5f, c.y - 1.5f), 5.0f, col, 16, 1.5f);
    dl->AddLine(ImVec2(c.x + 2.2f, c.y + 2.2f), ImVec2(c.x + 6.0f, c.y + 6.0f), col, 1.6f);
}

static void IcoCheck(ImDrawList* dl, ImVec2 c, float r, ImU32 col, float th)
{
    ImVec2 p[3] = { ImVec2(c.x - r, c.y + r * 0.05f), ImVec2(c.x - r * 0.3f, c.y + r * 0.75f), ImVec2(c.x + r, c.y - r * 0.65f) };
    dl->AddPolyline(p, 3, col, ImDrawFlags_None, th);
}

static void IcoGrid(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    for (int i = 0; i < 4; ++i)
    {
        const ImVec2 a(c.x + (i % 2 ? 1.0f : -6.0f), c.y + (i / 2 ? 1.0f : -6.0f));
        dl->AddRect(a, ImVec2(a.x + 5.0f, a.y + 5.0f), col, 0.5f, 0, 1.4f);
    }
}

static void IcoTerm(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddRect(ImVec2(c.x - 7, c.y - 6), ImVec2(c.x + 7, c.y + 6), col, 1.5f, 0, 1.4f);
    Poly(dl, c, 0.9f, { { 7, 8 },{ 10, 10 },{ 7, 12 } }, col, false, 1.4f);
    dl->AddLine(ImVec2(c.x + 1, c.y + 3), ImVec2(c.x + 4, c.y + 3), col, 1.4f);
}

static void IcoBars(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddRectFilled(ImVec2(c.x - 6, c.y + 0), ImVec2(c.x - 3, c.y + 6), col);
    dl->AddRectFilled(ImVec2(c.x - 1.5f, c.y - 6), ImVec2(c.x + 1.5f, c.y + 6), col);
    dl->AddRectFilled(ImVec2(c.x + 3, c.y - 3), ImVec2(c.x + 6, c.y + 6), col);
}

static void IcoInfo(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddCircle(c, 6.0f, col, 16, 1.4f);
    dl->AddLine(ImVec2(c.x, c.y - 0.5f), ImVec2(c.x, c.y + 3.0f), col, 1.5f);
    dl->AddCircleFilled(ImVec2(c.x, c.y - 3.0f), 1.0f, col);
}

static void IcoGamepad(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddRect(ImVec2(c.x - 7.5f, c.y - 4.5f), ImVec2(c.x + 7.5f, c.y + 4.5f), col, 3.5f, 0, 1.4f);
    dl->AddLine(ImVec2(c.x - 4.5f, c.y), ImVec2(c.x - 1.5f, c.y), col, 1.4f);
    dl->AddLine(ImVec2(c.x - 3.0f, c.y - 1.5f), ImVec2(c.x - 3.0f, c.y + 1.5f), col, 1.4f);
    dl->AddCircleFilled(ImVec2(c.x + 3.0f, c.y - 1.0f), 1.0f, col);
    dl->AddCircleFilled(ImVec2(c.x + 5.0f, c.y + 1.0f), 1.0f, col);
}

static void IcoFile(ImDrawList* dl, ImVec2 c, ImU32 col)
{
    dl->AddCircle(c, 3.0f, col, 12, 1.3f);
    dl->AddCircleFilled(c, 1.1f, col);
}

// Section icons in the inspector: 0 move, 1 cube, 2 ring, 3 grid
static void SecIcon(ImDrawList* dl, int idx, ImVec2 c, ImU32 col)
{
    switch (idx)
    {
    case 0:
        Poly(dl, c, 0.75f, { { 10, 2 },{ 10, 18 } }, col, false, 1.4f);
        Poly(dl, c, 0.75f, { { 2, 10 },{ 18, 10 } }, col, false, 1.4f);
        Poly(dl, c, 0.75f, { { 7.5f, 4.5f },{ 10, 2 },{ 12.5f, 4.5f } }, col, false, 1.4f);
        Poly(dl, c, 0.75f, { { 7.5f, 15.5f },{ 10, 18 },{ 12.5f, 15.5f } }, col, false, 1.4f);
        Poly(dl, c, 0.75f, { { 4.5f, 7.5f },{ 2, 10 },{ 4.5f, 12.5f } }, col, false, 1.4f);
        Poly(dl, c, 0.75f, { { 15.5f, 7.5f },{ 18, 10 },{ 15.5f, 12.5f } }, col, false, 1.4f);
        break;
    case 1: IcoCube(dl, c, 7.0f, col, false); break;
    case 2: dl->AddCircle(c, 7.0f, col, 18, 1.4f); dl->AddCircle(c, 2.6f, col, 12, 1.4f); break;
    case 4: IcoSun(dl, c, col); break;
    default: dl->AddRect(ImVec2(c.x - 7, c.y - 7), ImVec2(c.x + 7, c.y + 7), col, 1.5f, 0, 1.4f); IcoGrid(dl, ImVec2(c.x - 0.5f, c.y - 0.5f), col); break;
    }
}

// Toolbar icons (12), drawn in a 20x20 box centred on c
static void ToolIcon(ImDrawList* dl, int i, ImVec2 c, ImU32 col)
{
    const float s = 1.05f, th = 1.5f;
    switch (i)
    {
    case 0:  Poly(dl, c, s, { { 4, 3 },{ 14, 3 },{ 17, 6 },{ 17, 17 },{ 4, 17 } }, col, true, th);
        Poly(dl, c, s, { { 7, 3 },{ 7, 8 },{ 13, 8 },{ 13, 3 } }, col, false, th);
        Poly(dl, c, s, { { 7, 17 },{ 7, 12 },{ 14, 12 },{ 14, 17 } }, col, false, th); break;
    case 1:  Poly(dl, c, s, { { 5, 17 },{ 5, 3 } }, col, false, th);
        Poly(dl, c, s, { { 5, 4 },{ 15, 4 },{ 13, 7 },{ 15, 10 },{ 5, 10 } }, col, false, th); break;
    case 2:  Poly(dl, c, s, { { 10, 3 },{ 18, 7 },{ 10, 11 },{ 2, 7 } }, col, true, th);
        Poly(dl, c, s, { { 2, 11 },{ 10, 15 },{ 18, 11 } }, col, false, th); break;
    case 3:  Poly(dl, c, s, { { 4, 16 },{ 5, 12 },{ 13, 4 },{ 16, 7 },{ 8, 15 } }, col, true, th);
        Poly(dl, c, s, { { 12, 5 },{ 15, 8 } }, col, false, th); break;
    case 4:  Poly(dl, c, s, { { 10, 2 },{ 10, 18 } }, col, false, th);
        Poly(dl, c, s, { { 2, 10 },{ 18, 10 } }, col, false, th);
        Poly(dl, c, s, { { 8, 4 },{ 10, 2 },{ 12, 4 } }, col, false, th);
        Poly(dl, c, s, { { 8, 16 },{ 10, 18 },{ 12, 16 } }, col, false, th);
        Poly(dl, c, s, { { 4, 8 },{ 2, 10 },{ 4, 12 } }, col, false, th);
        Poly(dl, c, s, { { 16, 8 },{ 18, 10 },{ 16, 12 } }, col, false, th); break;
    case 5:  dl->PathArcTo(c, 6.5f * s, 0.9f, 5.5f, 20); dl->PathStroke(col, ImDrawFlags_None, th);
        Poly(dl, c, s, { { 4, 3 },{ 4, 7 },{ 8, 7 } }, col, false, th); break;
    case 6:  Poly(dl, c, s, { { 10, 4 },{ 10, 16 } }, col, false, th);
        Poly(dl, c, s, { { 4, 10 },{ 16, 10 } }, col, false, th); break;
    case 7:  Poly(dl, c, s, { { 5, 3 },{ 15, 10 },{ 10, 11 },{ 13, 16 },{ 11, 17 },{ 8, 12 },{ 5, 15 } }, col, true, th); break;
    case 8:  dl->AddCircle(c, 7.0f * s, col, 20, th);
        Poly(dl, c, s, { { 10, 6 },{ 10, 10 },{ 13, 12 } }, col, false, th); break;
    case 9:  Poly(dl, c, s, { { 3, 3 },{ 17, 3 },{ 17, 17 },{ 3, 17 } }, col, true, th);
        Poly(dl, c, s, { { 10, 6 },{ 10, 14 } }, col, false, th);
        Poly(dl, c, s, { { 6, 10 },{ 14, 10 } }, col, false, th); break;
    case 10: Poly(dl, c, s, { { 4, 16 },{ 16, 16 } }, col, false, th);
        Poly(dl, c, s, { { 6, 16 },{ 6, 9 },{ 7.2f, 5.8f },{ 10, 4.5f },{ 12.8f, 5.8f },{ 14, 9 },{ 14, 16 } }, col, false, th);
        Poly(dl, c, s, { { 10, 2.5f },{ 10, 4.5f } }, col, false, th); break;
    default: Poly(dl, c, s, { { 4, 4 },{ 7, 7 } }, col, false, th);
        Poly(dl, c, s, { { 16, 4 },{ 13, 7 } }, col, false, th);
        Poly(dl, c, s, { { 4, 16 },{ 7, 13 } }, col, false, th);
        Poly(dl, c, s, { { 16, 16 },{ 13, 13 } }, col, false, th);
        Poly(dl, c, s, { { 10, 8 },{ 10, 12 } }, col, false, th);
        Poly(dl, c, s, { { 8, 10 },{ 12, 10 } }, col, false, th); break;
    }
}

// OBLIVION logo: inverted triangle with glow
static void DrawLogo(ImDrawList* dl, ImVec2 tl, float w, float h, bool glow)
{
    ImVec2 o[3] = { ImVec2(tl.x + w * 0.07f, tl.y + h * 0.08f), ImVec2(tl.x + w * 0.93f, tl.y + h * 0.08f), ImVec2(tl.x + w * 0.5f, tl.y + h * 0.94f) };
    if (glow)
        for (int i = 6; i >= 1; --i)
            dl->AddPolyline(o, 3, IM_COL32(124, 58, 237, 12), ImDrawFlags_Closed, w * 0.085f + i * 3.0f);
    dl->AddPolyline(o, 3, IM_COL32(124, 70, 235, 255), ImDrawFlags_Closed, w * 0.085f);
    dl->AddPolyline(o, 3, IM_COL32(170, 140, 255, 150), ImDrawFlags_Closed, w * 0.02f);
    const ImVec2 a(tl.x + w * 0.28f, tl.y + h * 0.30f), b(tl.x + w * 0.72f, tl.y + h * 0.30f), c(tl.x + w * 0.5f, tl.y + h * 0.66f);
    dl->AddTriangleFilled(a, b, c, IM_COL32(92, 38, 196, 255));
    dl->AddTriangle(a, b, c, IM_COL32(205, 182, 255, 255), 1.5f);
}

// ----------------------------------------------------------------------------
//  Panel helper
// ----------------------------------------------------------------------------
static const ImGuiWindowFlags kBare =
ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
static const ImGuiWindowFlags kNoScroll = kBare | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

static bool BeginPanel(const char* id, ImVec2 pos, ImVec2 size, ImGuiWindowFlags flags, ImU32 bg)
{
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
    ImGui::PushStyleColor(ImGuiCol_Border, K::Border);
    const bool visible = ImGui::Begin(id, nullptr, flags | kBare);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    return visible;
}

static void SetupStyle()
{
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 4; s.PopupRounding = 4; s.FrameRounding = 3; s.ScrollbarRounding = 2; s.ScrollbarSize = 5;
    s.WindowBorderSize = 1; s.PopupBorderSize = 1; s.FrameBorderSize = 1;
    s.ItemSpacing = ImVec2(8, 4);
    s.WindowPadding = ImVec2(6, 6);      // popups only; every panel pushes its own 0 padding
    auto C = [](ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); };
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = C(K::Text);
    c[ImGuiCol_TextDisabled] = C(K::Dim);
    c[ImGuiCol_WindowBg] = C(K::Panel);
    c[ImGuiCol_PopupBg] = C(IM_COL32(22, 25, 36, 255));
    c[ImGuiCol_Border] = C(K::Border);
    c[ImGuiCol_FrameBg] = C(IM_COL32(13, 15, 21, 255));
    c[ImGuiCol_FrameBgHovered] = C(IM_COL32(18, 21, 30, 255));
    c[ImGuiCol_FrameBgActive] = C(IM_COL32(18, 21, 30, 255));
    c[ImGuiCol_Header] = C(IM_COL32(36, 42, 64, 255));
    c[ImGuiCol_HeaderHovered] = C(IM_COL32(45, 52, 78, 255));
    c[ImGuiCol_HeaderActive] = C(IM_COL32(55, 64, 96, 255));
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = C(IM_COL32(42, 47, 64, 255));
    c[ImGuiCol_ScrollbarGrabHovered] = C(IM_COL32(60, 66, 88, 255));
    c[ImGuiCol_ScrollbarGrabActive] = C(IM_COL32(80, 88, 116, 255));
    c[ImGuiCol_Separator] = C(K::Border);
}

// ----------------------------------------------------------------------------
//  UI state / data
// ----------------------------------------------------------------------------
enum { NODE_CUBE, NODE_GEM, NODE_SUN, NODE_FOLDER };

static ob::Renderer g_renderer;
static ID3D11Device* g_pd3dDevice = nullptr;
static ob::EditorCamera g_editorCamera;
#define g_cam g_editorCamera.camera

static const bool kDefaultCube = true;
static std::vector<ob::SceneDocument> g_scenes;
static int g_activeSceneIdx = 0;
static bool g_sceneRootOpen = true;
static char g_search[64] = "";
static float g_hierScroll = 0.0f;

static void ResetHierarchyViewForScene()
{
    g_sceneRootOpen = true;
    g_search[0] = '\0';
    g_hierScroll = 0.0f;
}

static std::vector<ob::SceneObjectData> g_clipboard;
static std::string g_scenesDir;
static std::vector<std::string> g_projectSceneFiles;

// Hierarchy inline rename state
static ob::ObjID g_renamingId = 0;
static char      g_renameBuf[128] = "";
static bool      g_renameFocus = false;

// Gizmo state (declared early so scene switching / undo can reset cleanly)
static int              g_gizmoActiveAxis = -1;
static ob::ObjID        g_gizmoActiveObj = 0;
static int              g_gizmoActiveTool = -1;
static ob::Vec3         g_gizmoDragStartVec(0.0f, 0.0f, 0.0f);
static ob::WorldPosition g_gizmoDragStartWorldPosition;
static bool              g_gizmoHasStartWorldPosition = false;
static ob::Vec3         g_gizmoDragOrigin(0.0f, 0.0f, 0.0f);
static ob::Vec3         g_gizmoDragAxisDir(1.0f, 0.0f, 0.0f);
static ob::Mat4         g_gizmoInvParent = ob::Identity();
static bool             g_gizmoHasParent = false;
static float            g_gizmoDragStartT = 0.0f;
static float            g_gizmoDragRefLen = 1.0f;
static bool             g_gizmoRotUsePlane = false;
static float            g_gizmoRotPrevAngle = 0.0f;
static float            g_gizmoDragAccum = 0.0f;
static ImVec2           g_gizmoRotScreenDir(1.0f, 0.0f);
static bool             g_gizmoHasUndoSnap = false;
static bool             g_gizmoDidModify = false;
static ob::SceneSnapshot g_gizmoUndoSnap;

static ob::SceneDocument& ActiveScene()
{
    if (g_scenes.empty())
    {
        g_scenes.emplace_back();
        ob::InitDefaultScene(g_scenes.back(), kDefaultCube);
        g_activeSceneIdx = 0;
    }
    if (g_activeSceneIdx < 0 || g_activeSceneIdx >= (int)g_scenes.size())
        g_activeSceneIdx = 0;
    return g_scenes[g_activeSceneIdx];
}

static void ResetGizmoDrag()
{
    if (g_gizmoHasUndoSnap && g_gizmoDidModify)
        ob::PushUndoSnapshot(ActiveScene(), g_gizmoUndoSnap);

    g_gizmoActiveAxis = -1;
    g_gizmoActiveObj = 0;
    g_gizmoActiveTool = -1;
    g_gizmoHasStartWorldPosition = false;
    g_gizmoHasParent = false;
    g_gizmoDragRefLen = 1.0f;
    g_gizmoRotUsePlane = false;
    g_gizmoRotPrevAngle = 0.0f;
    g_gizmoDragAccum = 0.0f;
    g_gizmoHasUndoSnap = false;
    g_gizmoDidModify = false;
}

static const char* ObjectTypeLabel(const ob::SceneObjectData* o)
{
    if (!o) return "Scene";
    if (o->hasMesh)
    {
        const int m = std::clamp(o->meshIdx, 0, (int)ob::PRIM_COUNT - 1);
        static char buf[48];
        snprintf(buf, sizeof(buf), "Mesh (%s)", ob::kPrimitiveNames[m]);
        return buf;
    }
    if (o->hasCamera) return "Camera";
    if (o->hasLight) return "Directional Light";
    return "GameObject";
}

struct PNode { int level; const char* name; bool file; bool hasKids; bool open; };
static std::vector<PNode> g_proj = {
    { 0, "Assets", false, true, true },{ 1, "Models", false, false, false },{ 1, "Textures", false, false, false },
    { 1, "Materials", false, false, false },{ 1, "Scenes", false, true, true },
    { 1, "Scripts", false, false, false },{ 1, "Shaders", false, false, false },
};

struct LogLine { int type; std::string msg; };   // 0 = info, 1 = success
static std::vector<LogLine> g_log = {
    { 0, "OBLIVION Engine v1.0.0" },{ 0, "DirectX 11 Renderer initialized." },
    { 1, "Editor ready!" },
};
static float g_logScroll = 0.0f;
static void LogInfo(const std::string& m) { g_log.push_back({ 0, m }); }
static void LogSuccess(const std::string& m) { g_log.push_back({ 1, m }); }

static void RefreshProjectScenes()
{
    if (g_scenesDir.empty())
        g_scenesDir = ob::ResolveScenesDirectory();
    g_projectSceneFiles = ob::ScanSceneFiles(g_scenesDir);
}

static void InitScene()
{
    RefreshProjectScenes();
    g_scenes.clear();
    g_scenes.emplace_back();
    ob::InitDefaultScene(g_scenes.back(), kDefaultCube);
    g_activeSceneIdx = 0;
    g_cam = g_scenes.back().editorCam;
}

static int  g_viewTab = 1;             // 0 Scene, 1 Game, 2 Asset Browser
static int  g_consoleTab = 0;
static bool g_playing = false, g_paused = false;   // start in edit/stop mode; Play button enters the sim

// Play mode state: snapshot taken when Play is pressed, restored on Stop so
// edits made while playing never persist into the edited scene.
static ob::SceneSnapshot g_playState;
static bool g_playStateValid = false;
static ob::ScenePhysicsRuntime g_physicsRuntime;
static bool g_physicsRuntimeValid = false;
static double g_physicsFixedAccumulatorUi = 0.0;

static void StartPlayMode()
{
    ob::SceneDocument& doc = ActiveScene();
    g_playState = ob::CaptureSnapshot(ActiveScene(), "Play state");
    g_playStateValid = true;
    g_physicsRuntimeValid = g_physicsRuntime.BuildFromScene(doc);
    g_physicsFixedAccumulatorUi = 0.0;
    if (!g_physicsRuntimeValid)
        LogInfo(std::string("Physics runtime build failed: ") + g_physicsRuntime.LastError());
    else
    {
        const ob::PhysicsRuntimeStats& st = g_physicsRuntime.Stats();
        LogInfo("Physics runtime built (" + std::to_string(st.bodyCount) +
            " bodies, " + std::to_string(st.colliderCount) + " colliders).");
    }
    g_playing = true;
    g_paused = false;
    LogInfo("Play mode started.");
}

static void StopPlayMode()
{
    if (g_playStateValid)
    {
        ob::SceneDocument& doc = ActiveScene();
        doc.objs = g_playState.objs;
        doc.selectedId = g_playState.selectedId;
        doc.nextId = g_playState.nextId;
        g_playStateValid = false;
    }
    g_physicsRuntime.Reset();
    g_physicsRuntimeValid = false;
    g_physicsFixedAccumulatorUi = 0.0;
    g_playing = false;
    g_paused = false;
    LogInfo("Play mode stopped.");
}
// Transform gizmo mode: 0 = Move, 1 = Rotate, 2 = Scale.
static int g_transformTool = 0;
// Inspector: which sections are expanded
static bool  g_secOpen[6] = { true, true, true, true, true, true };

// Stats shown in the status text / performance panel (measured by PerfMonitor)
struct EngineStats { float fps = 0, cpu = 0, gpu = 0, ms = 0; };   // filled by g_perf (real measurements)
static EngineStats g_stats;

static HWND g_hwnd = nullptr;

// ----------------------------------------------------------------------------
//  Small widgets (with Undo snapshot integration)
// ----------------------------------------------------------------------------
static bool CheckBox(const char* id, ImDrawList* dl, ImVec2 c, bool* v, const char* undoLabel = nullptr)
{
    const ImVec2 tl(c.x - 9, c.y - 9), br(c.x + 9, c.y + 9);
    ImGui::SetCursorScreenPos(tl);
    ImGui::InvisibleButton(id, ImVec2(18, 18));
    const bool pressed = ImGui::IsItemClicked();
    if (pressed)
    {
        if (undoLabel) ob::PushUndo(ActiveScene(), undoLabel);
        *v = !*v;
    }
    if (*v) { dl->AddRectFilled(tl, br, IM_COL32(47, 125, 225, 255), 3.0f); IcoCheck(dl, c, 5.0f, IM_COL32(255, 255, 255, 255), 2.0f); }
    else { dl->AddRect(tl, br, IM_COL32(80, 88, 110, 255), 3.0f, 0, 1.3f); }
    return pressed;
}

// Inspector number fields:  drag = scrub the value,  click = type a value (Enter / click away = apply, Esc = cancel)
static ImGuiID g_editId = 0;
static char    g_editBuf[32] = "";
static char    g_editOrig[32] = "";
static bool    g_editFirst = false;
static int     g_editFrame = 0;
static bool    g_cellDragged = false;
static bool    g_scrubUndoReady = false;
static ImGuiID g_scrubUndoId = 0;
static ob::SceneSnapshot g_scrubUndoSnap;
static bool    g_editUndoReady = false;
static ob::SceneSnapshot g_editUndoSnap;

static void DragCell(ImDrawList* dl, const char* id, ImVec2 tl, ImVec2 sz, float* v, const char* fmt,
    float speed, const char* axis, float textDX, bool alwaysBg,
    float lo = -FLT_MAX, float hi = FLT_MAX)
{
    const ImGuiID wid = ImGui::GetID(id);
    const ImVec2 br(tl.x + sz.x, tl.y + sz.y);
    const float cy = tl.y + sz.y * 0.5f;

    if (v && g_editId == wid)
    {
        // ---- typing mode: same look as the cell, the number is editable ----
        dl->AddRectFilled(tl, br, IM_COL32(34, 38, 54, 255), 3.0f);
        if (axis) Txt(dl, R125, ImVec2(tl.x + 3, cy), K::AxisDim, axis);

        const float x0 = tl.x + textDX - 2.0f;
        ImGui::PushID(id);
#if IMGUI_VERSION_NUM >= 19200
        ImGui::PushFont(R13.f, R13.s);
#else
        ImGui::PushFont(R13.f);
#endif
        ImGui::SetCursorScreenPos(ImVec2(x0, tl.y));
        ImGui::SetNextItemWidth(br.x - x0);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, (sz.y - ImGui::GetFontSize()) * 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, K::TextHi);
        if (g_editFirst) { ImGui::SetKeyboardFocusHere(); g_editFirst = false; }
        const bool enter = ImGui::InputText("##edit", g_editBuf, sizeof(g_editBuf),
            ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivated = ImGui::IsItemDeactivated();
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(2);
        ImGui::PopFont();
        ImGui::PopID();

        const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape);
        if ((enter || deactivated) && !escape && strcmp(g_editBuf, g_editOrig) != 0)
        {
            char* end = nullptr;
            const double nv = strtod(g_editBuf, &end);
            if (end != g_editBuf)
            {
                if (g_editUndoReady)
                {
                    ob::PushUndoSnapshot(ActiveScene(), g_editUndoSnap);
                    g_editUndoReady = false;
                }
                *v = ImClamp((float)nv, lo, hi);
            }
        }
        if (enter || deactivated || escape || (!active && ImGui::GetFrameCount() > g_editFrame + 2))
        {
            g_editId = 0;
            g_editUndoReady = false;
        }
        return;
    }

    // ---- normal mode ----
    ImGui::SetCursorScreenPos(tl);
    ImGui::InvisibleButton(id, sz);
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    if (v && (hov || act)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (v && ImGui::IsItemActivated())
    {
        g_cellDragged = false;
        g_scrubUndoSnap = ob::CaptureSnapshot(ActiveScene(), "Edit Property");
        g_scrubUndoId = wid;
        g_scrubUndoReady = true;
    }
    if (v && act)
    {
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) g_cellDragged = true;
        if (g_cellDragged) *v = ImClamp(*v + ImGui::GetIO().MouseDelta.x * speed, lo, hi);
    }
    if (v && ImGui::IsItemDeactivated())
    {
        if (g_cellDragged && g_scrubUndoReady && g_scrubUndoId == wid)
            ob::PushUndoSnapshot(ActiveScene(), g_scrubUndoSnap);
        g_scrubUndoReady = false;

        if (!g_cellDragged && hov)      // a click without dragging: start typing
        {
            snprintf(g_editBuf, sizeof(g_editBuf), fmt, *v);
            snprintf(g_editOrig, sizeof(g_editOrig), "%s", g_editBuf);
            g_editUndoSnap = ob::CaptureSnapshot(ActiveScene(), "Edit Property");
            g_editUndoReady = true;
            g_editId = wid;
            g_editFirst = true;
            g_editFrame = ImGui::GetFrameCount();
        }
    }
    if (alwaysBg || act) dl->AddRectFilled(tl, br, act ? IM_COL32(34, 38, 54, 255) : K::Field, 3.0f);
    else if (hov)        dl->AddRectFilled(tl, br, IM_COL32(26, 30, 42, 255), 3.0f);
    if (axis) Txt(dl, R125, ImVec2(tl.x + 3, cy), K::AxisDim, axis);
    if (v)
    {
        char b[32];
        snprintf(b, sizeof(b), fmt, *v);
        Txt(dl, R13, ImVec2(tl.x + textDX, cy), K::TextHi, b);
    }
}

static void Dropdown(ImDrawList* dl, const char* id, ImVec2 tl, ImVec2 sz, const char* const* items, int count, int* cur)
{
    ImGui::SetCursorScreenPos(tl);
    ImGui::InvisibleButton(id, sz);
    const bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(tl, ImVec2(tl.x + sz.x, tl.y + sz.y), hov ? IM_COL32(28, 32, 44, 255) : K::Field, 3.0f);
    const float cy = tl.y + sz.y * 0.5f;
    const int safeCur = (*cur >= 0 && *cur < count) ? *cur : 0;
    if (count > 0 && items && items[safeCur])
        Txt(dl, R13, ImVec2(tl.x + 3, cy), K::TextHi, items[safeCur]);
    else if (count > 0 && items)
        Txt(dl, R13, ImVec2(tl.x + 3, cy), K::TextHi, "(none)");
    IcoChev(dl, ImVec2(tl.x + sz.x - 8, cy), 3.5f, K::Label, true);
    char pid[64];
    snprintf(pid, sizeof(pid), "%s_popup", id);
    if (ImGui::IsItemClicked()) ImGui::OpenPopup(pid);
    ImGui::SetNextWindowPos(ImVec2(tl.x, tl.y + sz.y + 2));
    ImGui::SetNextWindowSize(ImVec2(sz.x, 0));
    if (ImGui::BeginPopup(pid))
    {
        for (int i = 0; i < count; ++i)
            if (ImGui::Selectable(items[i], *cur == i) && *cur != i)
            {
                ob::PushUndo(ActiveScene(), "Change Property");
                *cur = i;
            }
        ImGui::EndPopup();
    }
}

// Colour field: click opens a colour picker
static ImGuiID g_colorUndoId = 0;
static bool    g_colorChanged = false;
static ob::SceneSnapshot g_colorUndoSnap;

static void ColorSwatch(ImDrawList* dl, const char* id, ImVec2 tl, ImVec2 sz, float* rgb)
{
    const ImGuiID wid = ImGui::GetID(id);
    ImGui::SetCursorScreenPos(tl);
    ImGui::InvisibleButton(id, sz);
    const bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(tl, ImVec2(tl.x + sz.x, tl.y + sz.y), hov ? IM_COL32(28, 32, 44, 255) : K::Field, 3.0f);
    dl->AddRectFilled(ImVec2(tl.x + 3, tl.y + 3), ImVec2(tl.x + sz.x - 3, tl.y + sz.y - 3),
        ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0], rgb[1], rgb[2], 1.0f)), 2.0f);
    char pid[64];
    snprintf(pid, sizeof(pid), "%s_popup", id);
    if (ImGui::IsItemClicked())
    {
        g_colorUndoSnap = ob::CaptureSnapshot(ActiveScene(), "Edit Color");
        g_colorUndoId = wid;
        g_colorChanged = false;
        ImGui::OpenPopup(pid);
    }
    ImGui::SetNextWindowPos(ImVec2(tl.x, tl.y + sz.y + 2));
    if (ImGui::BeginPopup(pid))
    {
        if (ImGui::ColorPicker3("##picker", rgb, ImGuiColorEditFlags_NoSidePreview))
            g_colorChanged = true;
        ImGui::EndPopup();
    }
    else if (g_colorUndoId == wid)
    {
        if (g_colorChanged)
            ob::PushUndoSnapshot(ActiveScene(), g_colorUndoSnap);
        g_colorUndoId = 0;
        g_colorChanged = false;
    }
}

// ----------------------------------------------------------------------------
//  Scene Management Actions (Milestones 10 - 17)
// ----------------------------------------------------------------------------
static void SwitchToScene(int index)
{
    if (index < 0 || index >= (int)g_scenes.size()) return;
    if (index == g_activeSceneIdx) return;

    if (g_playing) StopPlayMode();
    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;

    if (!g_scenes.empty() && g_activeSceneIdx >= 0 && g_activeSceneIdx < (int)g_scenes.size())
        g_scenes[g_activeSceneIdx].editorCam = g_cam;

    g_activeSceneIdx = index;
    g_cam = g_scenes[g_activeSceneIdx].editorCam;
    ResetHierarchyViewForScene();
    LogInfo("Switched to scene: " + g_scenes[g_activeSceneIdx].name);
}

static void CloseSceneTab(int index)
{
    if (g_scenes.size() <= 1 || index < 0 || index >= (int)g_scenes.size()) return;
    if (g_playing && index == g_activeSceneIdx) StopPlayMode();
    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;

    const std::string closedName = g_scenes[index].name;
    g_scenes.erase(g_scenes.begin() + index);
    if (g_activeSceneIdx >= (int)g_scenes.size())
        g_activeSceneIdx = (int)g_scenes.size() - 1;
    else if (g_activeSceneIdx > index)
        --g_activeSceneIdx;
    g_cam = g_scenes[g_activeSceneIdx].editorCam;
    ResetHierarchyViewForScene();
    LogInfo("Closed scene tab: " + closedName);
}

static void ActionNewScene()
{
    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;
    if (!g_scenes.empty())
        g_scenes[g_activeSceneIdx].editorCam = g_cam;

    ob::SceneDocument doc;
    ob::InitDefaultScene(doc, kDefaultCube);

    // Give a unique display name across open scenes
    int num = 1;
    for (;;)
    {
        std::string cand = (num == 1) ? "UntitledScene" : ("UntitledScene " + std::to_string(num));
        bool used = false;
        for (const auto& s : g_scenes)
            if (s.name == cand) { used = true; break; }
        if (!used) { doc.name = cand; break; }
        ++num;
    }

    g_scenes.push_back(std::move(doc));
    g_activeSceneIdx = (int)g_scenes.size() - 1;
    g_cam = g_scenes.back().editorCam;
    ResetHierarchyViewForScene();
    LogSuccess("Created new scene: " + g_scenes.back().name);
}

static bool ActionOpenSceneFromPath(const std::string& path)
{
    if (path.empty()) return false;
    if (g_playing) StopPlayMode();
    for (int i = 0; i < (int)g_scenes.size(); ++i)
    {
        if (!g_scenes[i].filePath.empty() && g_scenes[i].filePath == path)
        {
            SwitchToScene(i);
            return true;
        }
    }

    ob::SceneDocument loaded;
    if (!ob::LoadSceneFile(loaded, path))
    {
        LogInfo("Failed to load scene: " + path);
        return false;
    }

    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;

    // Replace initial untouched default scene if it has no path and is clean
    if (g_scenes.size() == 1 && g_scenes[0].filePath.empty() && !g_scenes[0].dirty && g_scenes[0].undoStack.empty())
    {
        g_scenes[0] = std::move(loaded);
        g_activeSceneIdx = 0;
    }
    else
    {
        g_scenes[g_activeSceneIdx].editorCam = g_cam;
        g_scenes.push_back(std::move(loaded));
        g_activeSceneIdx = (int)g_scenes.size() - 1;
    }

    g_cam = g_scenes[g_activeSceneIdx].editorCam;
    ResetHierarchyViewForScene();
    RefreshProjectScenes();
    // Preload imported meshes outside the render pass (cached/no-op for already loaded assets).
    {
        std::vector<ob::SceneObject> preloadObjs;
        const auto& loadedScene = g_scenes[g_activeSceneIdx];
        preloadObjs.reserve(loadedScene.objs.size());
        for (const auto& o : loadedScene.objs)
        {
            if (!o.hasMesh || o.meshAssetPath.empty()) continue;
            ob::SceneObject so;
            so.meshAssetPath = o.meshAssetPath;
            preloadObjs.push_back(so);
        }
        if (!preloadObjs.empty()) g_renderer.PreloadSceneMeshes(preloadObjs.data(), static_cast<int>(preloadObjs.size()));
    }
    LogSuccess("Loaded scene: " + g_scenes[g_activeSceneIdx].name);
    return true;
}

static bool ActionOpenSceneDialog()
{
    RefreshProjectScenes();
    char fileBuf[MAX_PATH] = "";
    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "OBLIVION Scene (*.scene)\0*.scene\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = g_scenesDir.c_str();
    ofn.lpstrDefExt = "scene";
    ofn.Flags = OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameA(&ofn))
        return ActionOpenSceneFromPath(fileBuf);
    return false;
}

static bool AssignObjMeshToObject(const std::string& path, ob::ObjID objectId)
{
    std::string error;
    if (!g_renderer.LoadMeshAsset(path, error))
    {
        LogInfo("Mesh import failed: " + error);
        return false;
    }

    ob::SceneDocument& doc = ActiveScene();
    ob::SceneObjectData* object = objectId != 0 ? ob::FindObj(doc, objectId) : nullptr;
    if (objectId != 0 && !object)
    {
        LogInfo("Mesh import canceled because the target object no longer exists.");
        return false;
    }
    if (!object)
    {
        const std::string objectName = std::filesystem::path(path).stem().string();
        object = ob::CreateEmptyObject(doc, objectName.empty() ? "Imported Mesh" : objectName);
    }
    else
    {
        ob::PushUndo(doc, "Assign Imported Mesh");
    }

    object->hasMesh = true;
    object->meshAssetPath = path;
    if (g_renderer.HasCLODMeshAsset(path))
        LogSuccess("Imported OBJ mesh with CLOD: " + std::filesystem::path(path).filename().string());
    else
        LogInfo("Imported OBJ mesh; CLOD hierarchy unavailable, rendering full detail: " +
            std::filesystem::path(path).filename().string());
    return true;
}

static bool ActionImportObjMeshDialog()
{
    char fileBuf[MAX_PATH] = "";
    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Wavefront OBJ Mesh (*.obj)\0*.obj\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = g_scenesDir.c_str();
    ofn.lpstrTitle = "Import a Wavefront OBJ Mesh";
    ofn.lpstrDefExt = "obj";
    ofn.Flags = OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameA(&ofn))
        return false;
    return AssignObjMeshToObject(fileBuf, ActiveScene().selectedId);
}

static bool ActionSaveSceneAs()
{
    RefreshProjectScenes();
    ob::SceneDocument& doc = ActiveScene();
    doc.editorCam = g_cam;

    char fileBuf[MAX_PATH] = "";
    snprintf(fileBuf, sizeof(fileBuf), "%s.scene", doc.name.c_str());

    OPENFILENAMEA ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "OBLIVION Scene (*.scene)\0*.scene\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = g_scenesDir.c_str();
    ofn.lpstrDefExt = "scene";
    ofn.Flags = OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (GetSaveFileNameA(&ofn))
    {
        if (ob::SaveSceneFile(doc, fileBuf))
        {
            RefreshProjectScenes();
            LogSuccess("Saved scene: " + doc.name);
            return true;
        }
        LogInfo(std::string("Failed to save scene: ") + fileBuf);
    }
    return false;
}

static bool ActionSaveScene()
{
    ob::SceneDocument& doc = ActiveScene();
    doc.editorCam = g_cam;
    if (doc.filePath.empty())
        return ActionSaveSceneAs();

    if (ob::SaveSceneFile(doc, doc.filePath))
    {
        RefreshProjectScenes();
        LogSuccess("Saved scene: " + doc.name);
        return true;
    }
    LogInfo("Failed to save scene: " + doc.filePath);
    return false;
}

static void ActionUndo()
{
    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;
    std::string label;
    if (ob::PerformUndo(ActiveScene(), &label))
        LogInfo("Undo: " + label);
}

static void ActionRedo()
{
    ResetGizmoDrag();
    g_editId = 0;
    g_renamingId = 0;
    std::string label;
    if (ob::PerformRedo(ActiveScene(), &label))
        LogInfo("Redo: " + label);
}

static void ActionCopy()
{
    ob::SceneDocument& doc = ActiveScene();
    if (doc.selectedId == 0) return;
    g_clipboard = ob::CopySubtree(doc, doc.selectedId);
    if (!g_clipboard.empty())
        LogInfo("Copied: " + g_clipboard.front().name);
}

static void ActionDeleteObject(ob::ObjID targetId)
{
    ob::SceneDocument& doc = ActiveScene();
    if (targetId == 0 || !ob::FindObj(doc, targetId)) return;
    ResetGizmoDrag();
    g_renamingId = 0;
    const ob::SceneObjectData* o = ob::FindObj(doc, targetId);
    const std::string nm = o ? o->name : "Object";
    if (ob::DeleteObjectSubtree(doc, targetId))
        LogInfo("Deleted: " + nm);
}

static void ActionDelete()
{
    ActionDeleteObject(ActiveScene().selectedId);
}

static void ActionCut()
{
    ActionCopy();
    ActionDelete();
}

static void ActionPaste()
{
    if (g_clipboard.empty()) return;
    ob::SceneDocument& doc = ActiveScene();
    const ob::SceneObjectData* sel = ob::FindObj(doc, doc.selectedId);
    const ob::ObjID parent = sel ? sel->parentId : 0;
    const ob::ObjID newId = ob::PasteSubtree(doc, g_clipboard, parent, true);
    if (newId != 0)
        LogInfo("Pasted object.");
}

static void ActionDuplicate()
{
    ob::SceneDocument& doc = ActiveScene();
    if (doc.selectedId == 0) return;
    const ob::ObjID newId = ob::DuplicateObjectSubtree(doc, doc.selectedId);
    if (newId != 0)
    {
        const ob::SceneObjectData* dup = ob::FindObj(doc, newId);
        if (dup) LogInfo("Duplicated: " + dup->name);
    }
}

static void BeginRenameObject(ob::ObjID id)
{
    const ob::SceneObjectData* o = ob::FindObj(ActiveScene(), id);
    if (!o) return;
    g_renamingId = id;
    snprintf(g_renameBuf, sizeof(g_renameBuf), "%s", o->name.c_str());
    g_renameFocus = true;
}

static void DrawCreateObjectMenuItems(ob::ObjID parentId)
{
    ob::SceneDocument& doc = ActiveScene();
    if (ImGui::MenuItem("Create Empty"))
    {
        auto* o = ob::CreateEmptyObject(doc, "GameObject", parentId);
        LogInfo("Created " + o->name);
    }
    if (ImGui::BeginMenu("3D Object"))
    {
        for (int p = 0; p < ob::PRIM_COUNT; ++p)
        {
            if (ImGui::MenuItem(ob::kPrimitiveNames[p]))
            {
                auto* o = ob::CreatePrimitiveObject(doc, (ob::PrimitiveKind)p, parentId);
                LogInfo("Created " + o->name);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Directional Light"))
    {
        auto* o = ob::CreateLightObject(doc, parentId);
        LogInfo("Created " + o->name);
    }
    if (ImGui::MenuItem("Camera"))
    {
        auto* o = ob::CreateCameraObject(doc, parentId);
        LogInfo("Created " + o->name);
    }
}

// ----------------------------------------------------------------------------
//  Tooltips for icons.  Panels register the icon under the mouse while they draw;
//  DrawEditor shows it after a short hover delay.  (No extra widgets, nothing moves.)
// ----------------------------------------------------------------------------
static const char* g_tipNow = nullptr;       // registered this frame (the last one wins)
static std::string g_tipTiming;              // text whose hover time is being measured
static double      g_tipSince = 0.0;

static void Tip(ImVec2 mn, ImVec2 mx, const char* text)
{
    if (text && text[0] && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(mn, mx)) g_tipNow = text;
}
static void TipAt(ImVec2 c, float half, const char* text) { Tip(ImVec2(c.x - half, c.y - half), ImVec2(c.x + half, c.y + half), text); }

static void ShowTooltip()
{
    if (g_tipNow)
    {
        if (g_tipTiming != g_tipNow) { g_tipTiming = g_tipNow; g_tipSince = ImGui::GetTime(); }
        else if (ImGui::GetTime() - g_tipSince > 0.35) ImGui::SetTooltip("%s", g_tipNow);
    }
    else g_tipTiming.clear();
    g_tipNow = nullptr;
}

// ----------------------------------------------------------------------------
//  Top bar: title, menus, toolbar, window controls
// ----------------------------------------------------------------------------
static bool g_openWorldRequested = false;
static void SetOpenWorldDemo(bool on);

static void DrawTopBar(ImVec2 disp, float ex)
{
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), disp, K::Bg);
    bg->AddRectFilled(ImVec2(0, 0), ImVec2(disp.x, 95), K::TopBg);
    bg->AddLine(ImVec2(0, 95.5f), ImVec2(disp.x, 95.5f), K::TopLine);

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(disp.x, 96));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##TopBar", nullptr, kNoScroll | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(3);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // --- window drag area (title bar) -------------------------------------
    ImGui::SetCursorScreenPos(ImVec2(0, 0));
    ImGui::InvisibleButton("##drag", ImVec2(disp.x - 140, 36));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
        ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    else if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 4.0f))
    {
        if (IsZoomed(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
        ReleaseCapture();
        SendMessage(g_hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
        ImGui::GetIO().AddMouseButtonEvent(0, false);
    }

    // --- logo + title -----------------------------------------------------
    DrawLogo(dl, ImVec2(20, 5), 47, 36, true);
    Tip(ImVec2(20, 5), ImVec2(67, 41), "OBLIVION Engine");
    TextFit(dl, SB20, 83, 20, 106, "OBLIVION", K::TextHi);

    // --- menu bar ---------------------------------------------------------
    static const char* kMenus[9] = { "File", "Edit", "View", "GameObject", "Component", "Physics", "Rendering", "Tools", "Help" };
    static const float kMenuX[9] = { 22, 84, 135, 187, 290, 387, 459, 548, 601 };
    for (int i = 0; i < 9; ++i)
    {
        const float w = TW(R14, kMenus[i]);
        const ImVec2 tl(kMenuX[i] - 11, 36);
        char pid[16];
        snprintf(pid, sizeof(pid), "menu%d", i);
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(tl);
        ImGui::InvisibleButton("m", ImVec2(w + 22, 24));
        const bool hov = ImGui::IsItemHovered();
        const bool clicked = ImGui::IsItemClicked();
        ImGui::PopID();
        if (clicked) ImGui::OpenPopup(pid);
        if (hov || ImGui::IsPopupOpen(pid)) dl->AddRectFilled(tl, ImVec2(tl.x + w + 22, tl.y + 24), K::Hover, 3.0f);
        Txt(dl, R14, ImVec2(kMenuX[i], 48), K::Text, kMenus[i]);
        ImGui::SetNextWindowPos(ImVec2(tl.x, 61));
        if (ImGui::BeginPopup(pid))
        {
            ob::SceneDocument& doc = ActiveScene();
            if (i == 0) // File
            {
                if (ImGui::MenuItem("New Scene", "Ctrl+N")) ActionNewScene();
                if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) ActionOpenSceneDialog();
                if (ImGui::BeginMenu("Recent / Project Scenes", !g_projectSceneFiles.empty()))
                {
                    for (const std::string& p : g_projectSceneFiles)
                    {
                        const std::string label = ob::SceneDisplayNameFromPath(p) + ".scene";
                        if (ImGui::MenuItem(label.c_str()))
                            ActionOpenSceneFromPath(p);
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Save Scene", "Ctrl+S")) ActionSaveScene();
                if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) ActionSaveSceneAs();
                ImGui::Separator();
                if (ImGui::MenuItem("Exit")) PostQuitMessage(0);
            }
            else if (i == 1) // Edit
            {
                const std::string undoTxt = doc.undoStack.empty() ? "Undo" : ("Undo " + doc.undoStack.back().label);
                const std::string redoTxt = doc.redoStack.empty() ? "Redo" : ("Redo " + doc.redoStack.back().label);
                if (ImGui::MenuItem(undoTxt.c_str(), "Ctrl+Z", false, !doc.undoStack.empty())) ActionUndo();
                if (ImGui::MenuItem(redoTxt.c_str(), "Ctrl+Y", false, !doc.redoStack.empty())) ActionRedo();
                ImGui::Separator();
                const bool hasSel = (doc.selectedId != 0 && ob::FindObj(doc, doc.selectedId) != nullptr);
                if (ImGui::MenuItem("Cut", "Ctrl+X", false, hasSel)) ActionCut();
                if (ImGui::MenuItem("Copy", "Ctrl+C", false, hasSel)) ActionCopy();
                if (ImGui::MenuItem("Paste", "Ctrl+V", false, !g_clipboard.empty())) ActionPaste();
                if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, hasSel)) ActionDuplicate();
                if (ImGui::MenuItem("Rename", "F2", false, hasSel)) BeginRenameObject(doc.selectedId);
                if (ImGui::MenuItem("Delete", "Del", false, hasSel)) ActionDelete();
            }
            else if (i == 3) // GameObject
            {
                DrawCreateObjectMenuItems(0);
            }
            else if (i == 4) // Component
            {
                ob::SceneObjectData* sel = ob::FindObj(doc, doc.selectedId);
                if (ImGui::MenuItem("Mesh Renderer", nullptr, sel && sel->hasMesh, sel && !sel->hasMesh))
                {
                    ob::PushUndo(doc, "Add Mesh Renderer");
                    sel->hasMesh = true;
                }
                if (ImGui::MenuItem("Light", nullptr, sel && sel->hasLight, sel && !sel->hasLight))
                {
                    ob::PushUndo(doc, "Add Light");
                    sel->hasLight = true;
                }
                if (ImGui::MenuItem("Camera", nullptr, sel && sel->hasCamera, sel && !sel->hasCamera))
                {
                    ob::PushUndo(doc, "Add Camera");
                    sel->hasCamera = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Rigidbody", nullptr, sel && sel->hasPhysicsBody, sel && !sel->hasPhysicsBody))
                {
                    ob::PushUndo(doc, "Add Rigidbody");
                    sel->hasPhysicsBody = true;
                    if (!sel->hasCollider) sel->hasCollider = true; // common authoring default
                }
                if (ImGui::MenuItem("Box Collider", nullptr, sel && sel->hasCollider && sel->colliderShape == 0, sel != nullptr))
                {
                    ob::PushUndo(doc, "Add Box Collider");
                    sel->hasCollider = true;
                    sel->colliderShape = 0;
                }
                if (ImGui::MenuItem("Sphere Collider", nullptr, sel && sel->hasCollider && sel->colliderShape == 1, sel != nullptr))
                {
                    ob::PushUndo(doc, "Add Sphere Collider");
                    sel->hasCollider = true;
                    sel->colliderShape = 1;
                    if (sel->colliderRadius <= 0.0f) sel->colliderRadius = 0.5f;
                }
                if (ImGui::MenuItem("Capsule Collider", nullptr, sel && sel->hasCollider && sel->colliderShape == 2, sel != nullptr))
                {
                    ob::PushUndo(doc, "Add Capsule Collider");
                    sel->hasCollider = true;
                    sel->colliderShape = 2;
                    if (sel->colliderRadius <= 0.0f) sel->colliderRadius = 0.5f;
                    if (sel->colliderCapsuleHalfHeight < 0.0f) sel->colliderCapsuleHalfHeight = 0.5f;
                }
            }
            else if (i == 5) // Physics
            {
                if (ImGui::MenuItem("Rebuild Runtime (Play Mode builds automatically)", nullptr, false, false)) {}
                if (ImGui::MenuItem("Step Simulation (during Play/Pause)", nullptr, false, g_playing && g_paused))
                {
                    ob::SceneDocument& playDoc = ActiveScene();
                    if (g_physicsRuntimeValid)
                    {
                        if (!g_physicsRuntime.Step(playDoc, 1.0 / 60.0))
                            LogInfo(std::string("Physics step failed: ") + g_physicsRuntime.LastError());
                    }
                }
                ImGui::Separator();
                const ob::PhysicsRuntimeStats& st = g_physicsRuntime.Stats();
                char line[256];
                snprintf(line, sizeof(line), "Runtime: %s | bodies=%d colliders=%d contacts=%d",
                    g_physicsRuntimeValid ? "ready" : "inactive", st.bodyCount, st.colliderCount, st.activeContactCount);
                ImGui::MenuItem(line, nullptr, false, false);
            }
            else if (i == 6) // Rendering
            {
                bool shadowsEnabled = g_renderer.IsShadowsEnabled();
                if (ImGui::MenuItem("Directional Shadows", nullptr, shadowsEnabled,
                    g_renderer.ShadowsAvailable()))
                    g_renderer.SetShadowsEnabled(!shadowsEnabled);
                ImGui::Separator();
                const bool openWorldOn = (g_renderer.WorldEnabled() || g_openWorldRequested);
                if (ImGui::MenuItem("Open World Demo (legacy)", "F4->Benchmark; use menu", openWorldOn))
                    SetOpenWorldDemo(!openWorldOn);
            }
            else if (i == 7) // Tools
            {
                if (ImGui::MenuItem("Import OBJ Mesh..."))
                    ActionImportObjMeshDialog();
                ImGui::Separator();
                if (ImGui::MenuItem("Profiler")) LogInfo("Tools > Profiler");
                if (ImGui::MenuItem("Build Settings...")) LogInfo("Tools > Build Settings...");
            }
            else
            {
                static const std::vector<const char*> kOther[9] = {
                    {}, {},
                    { "Hierarchy", "Inspector", "Console", "Project", "Performance" },
                    {}, {},
                    { "Rigidbody", "Collider", "Gravity Settings..." },
                    { "Lighting Settings...", "Post Processing", "Shader Graph" },
                    {},
                    { "Documentation", "About OBLIVION" },
                };
                for (const char* it : kOther[i])
                    if (ImGui::MenuItem(it)) LogInfo(std::string(kMenus[i]) + " > " + it);
            }
            ImGui::EndPopup();
        }
    }

    // --- status text (right) ---------------------------------------------
    char st[128];
    const ob::SceneDocument& curDoc = ActiveScene();
    snprintf(st, sizeof(st), "%s%s  |  FPS: %.0f | GPU: %.0f%% | %.1fms",
        curDoc.name.c_str(), curDoc.dirty ? "*" : "", g_stats.fps, g_stats.gpu, g_stats.ms);
    Txt(dl, R13, ImVec2(1657 + ex - TW(R13, st), 48), K::Text, st);

    // --- toolbar ----------------------------------------------------------
    static const float TX[12] = { 31, 71, 114, 160, 200, 238, 273, 305, 342, 385, 427, 468 };
    static const char* const kToolTips[12] = {
        "Save Scene (Ctrl+S)", "Open Scene (Ctrl+O)", "Layers", "Paint Tool", "Move Tool (W)", "Rotate Tool (E)",
        "Add Object", "Select Tool (Q)", "Time of Day", "Add Primitive", "Renderer Settings", "Scale Tool (R)" };

    for (int i = 0; i < 12; ++i)
    {
        const ImVec2 tl(TX[i] - 17, 59);

        ImGui::PushID(100 + i);
        ImGui::SetCursorScreenPos(tl);
        ImGui::InvisibleButton("t", ImVec2(34, 34));

        const bool hovered = ImGui::IsItemHovered();
        const bool clicked = ImGui::IsItemClicked();

        ImGui::PopID();

        if (i == 0 && clicked) ActionSaveScene();
        if (i == 1 && clicked) ImGui::OpenPopup("##tb_open_scene");
        if (i == 4 && clicked) g_transformTool = 0;
        if (i == 5 && clicked) g_transformTool = 1;
        if (i == 6 && clicked) ImGui::OpenPopup("##tb_add_obj");
        if (i == 9 && clicked) ImGui::OpenPopup("##tb_add_prim");
        if (i == 11 && clicked) g_transformTool = 2;

        const bool selected =
            (i == 4 && g_transformTool == 0) ||
            (i == 5 && g_transformTool == 1) ||
            (i == 11 && g_transformTool == 2);

        if (selected)
        {
            dl->AddRectFilled(
                tl,
                ImVec2(tl.x + 34, tl.y + 34),
                IM_COL32(75, 49, 133, 255),
                4.0f
            );
        }
        else if (hovered)
        {
            dl->AddRectFilled(
                tl,
                ImVec2(tl.x + 34, tl.y + 34),
                K::Hover,
                4.0f
            );
        }

        ToolIcon(
            dl,
            i,
            ImVec2(TX[i], 76),
            selected ? IM_COL32(210, 185, 255, 255) : K::Icon
        );

        Tip(
            tl,
            ImVec2(tl.x + 34, tl.y + 34),
            kToolTips[i]
        );
    }

    ImGui::SetNextWindowPos(ImVec2(TX[1] - 17, 95));
    if (ImGui::BeginPopup("##tb_open_scene"))
    {
        if (ImGui::MenuItem("New Scene (Ctrl+N)")) ActionNewScene();
        if (ImGui::MenuItem("Browse Scene File... (Ctrl+O)")) ActionOpenSceneDialog();
        if (!g_projectSceneFiles.empty())
        {
            ImGui::Separator();
            for (const std::string& p : g_projectSceneFiles)
            {
                const std::string lbl = ob::SceneDisplayNameFromPath(p) + ".scene";
                if (ImGui::MenuItem(lbl.c_str()))
                    ActionOpenSceneFromPath(p);
            }
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(ImVec2(TX[6] - 17, 95));
    if (ImGui::BeginPopup("##tb_add_obj"))
    {
        DrawCreateObjectMenuItems(0);
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(ImVec2(TX[9] - 17, 95));
    if (ImGui::BeginPopup("##tb_add_prim"))
    {
        ob::SceneDocument& doc = ActiveScene();
        for (int p = 0; p < ob::PRIM_COUNT; ++p)
        {
            if (ImGui::MenuItem(ob::kPrimitiveNames[p]))
            {
                auto* o = ob::CreatePrimitiveObject(doc, (ob::PrimitiveKind)p, 0);
                LogInfo("Created " + o->name);
            }
        }
        ImGui::EndPopup();
    }

    // play / pause / stop (centre, shifted with the window centre of the design)
    {
        // play
        const ImVec2 pt(757, 59), pb(812, 93);
        ImGui::SetCursorScreenPos(pt);
        ImGui::InvisibleButton("##play", ImVec2(55, 34));
        if (ImGui::IsItemClicked()) StartPlayMode();
        for (int k = 4; k >= 1; --k) dl->AddRectFilled(ImVec2(pt.x - k, pt.y - k), ImVec2(pb.x + k, pb.y + k), IM_COL32(109, 40, 217, 14), 6.0f);
        dl->AddRectFilled(pt, pb, ImGui::IsItemHovered() ? IM_COL32(128, 70, 245, 255) : IM_COL32(112, 54, 232, 255), 4.0f);
        dl->AddTriangleFilled(ImVec2(777, 67), ImVec2(777, 85), ImVec2(793, 76), IM_COL32(255, 255, 255, 255));
        Tip(pt, pb, "Play");

        // pause
        const ImVec2 qt(819, 59);
        ImGui::SetCursorScreenPos(qt);
        ImGui::InvisibleButton("##pause", ImVec2(46, 34));
        if (ImGui::IsItemClicked()) g_paused = !g_paused;
        dl->AddRectFilled(qt, ImVec2(qt.x + 46, qt.y + 34), g_paused ? IM_COL32(52, 56, 78, 255) : (ImGui::IsItemHovered() ? IM_COL32(36, 40, 54, 255) : IM_COL32(27, 30, 41, 255)), 4.0f);
        dl->AddRectFilled(ImVec2(835.5f, 66), ImVec2(840.5f, 86), IM_COL32(232, 234, 242, 255), 1.0f);
        dl->AddRectFilled(ImVec2(843.5f, 66), ImVec2(848.5f, 86), IM_COL32(232, 234, 242, 255), 1.0f);
        Tip(qt, ImVec2(qt.x + 46, qt.y + 34), g_paused ? "Resume" : "Pause");

        // stop
        const ImVec2 st0(872, 59);
        ImGui::SetCursorScreenPos(st0);
        ImGui::InvisibleButton("##stop", ImVec2(48, 34));
        if (ImGui::IsItemClicked()) StopPlayMode();
        dl->AddRectFilled(st0, ImVec2(st0.x + 48, st0.y + 34), ImGui::IsItemHovered() ? IM_COL32(54, 58, 74, 255) : IM_COL32(43, 46, 58, 255), 4.0f);
        dl->AddRectFilled(ImVec2(887, 67), ImVec2(905, 85), IM_COL32(190, 194, 206, 255), 1.5f);
        Tip(st0, ImVec2(st0.x + 48, st0.y + 34), "Stop");
    }

    // --- window controls --------------------------------------------------
    const float bx[3] = { 1537 + ex, 1581 + ex, 1625 + ex };
    for (int i = 0; i < 3; ++i)
    {
        const ImVec2 tl(bx[i], 0);
        ImGui::PushID(200 + i);
        ImGui::SetCursorScreenPos(tl);
        ImGui::InvisibleButton("w", ImVec2(44, 34));
        const bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked())
        {
            if (i == 0) ShowWindow(g_hwnd, SW_MINIMIZE);
            else if (i == 1) ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            else PostMessage(g_hwnd, WM_CLOSE, 0, 0);
        }
        ImGui::PopID();
        if (hov) dl->AddRectFilled(tl, ImVec2(tl.x + 44, tl.y + 34), i == 2 ? IM_COL32(196, 43, 28, 255) : K::Hover);
        const ImVec2 c(tl.x + 22, 17);
        const ImU32 col = IM_COL32(200, 204, 216, 255);
        if (i == 0) dl->AddLine(ImVec2(c.x - 6, c.y), ImVec2(c.x + 6, c.y), col, 1.2f);
        else if (i == 1)
        {
            if (IsZoomed(g_hwnd))
            {
                dl->AddRect(ImVec2(c.x - 5, c.y - 3), ImVec2(c.x + 3, c.y + 5), col, 0, 0, 1.2f);
                const ImVec2 back[3] = { ImVec2(c.x - 3, c.y - 5), ImVec2(c.x + 5, c.y - 5), ImVec2(c.x + 5, c.y + 3) };
                dl->AddPolyline(back, 3, col, ImDrawFlags_None, 1.2f);
            }
            else dl->AddRect(ImVec2(c.x - 5.5f, c.y - 5.5f), ImVec2(c.x + 5.5f, c.y + 5.5f), col, 0, 0, 1.2f);
        }
        else IcoX(dl, c, 6.0f, col, 1.3f);
        Tip(tl, ImVec2(tl.x + 44, tl.y + 34), i == 0 ? "Minimize" : (i == 1 ? (IsZoomed(g_hwnd) ? "Restore Down" : "Maximize") : "Close"));
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Hierarchy
// ----------------------------------------------------------------------------
static void DrawHierarchy(float ey)
{
    if (BeginPanel("##Hierarchy", ImVec2(9, 99), ImVec2(254, 587 + ey), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ob::SceneDocument& doc = ActiveScene();

        // header
        dl->AddRectFilled(ImVec2(10, 100), ImVec2(262, 127), K::Head, 3.0f, ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(10, 126.5f), ImVec2(262, 126.5f), K::Border);
        IcoGrid(dl, ImVec2(25, 113), K::Icon);
        Txt(dl, SB14, ImVec2(38, 113), K::TextHi, "Hierarchy");
        // quick '+' create button in header
        ImGui::SetCursorScreenPos(ImVec2(224, 104));
        ImGui::InvisibleButton("##hier_add", ImVec2(18, 18));
        if (ImGui::IsItemHovered()) dl->AddRectFilled(ImVec2(224, 104), ImVec2(242, 122), K::Hover, 3.0f);
        if (ImGui::IsItemClicked()) ImGui::OpenPopup("##hier_add_popup");
        dl->AddLine(ImVec2(233, 108), ImVec2(233, 118), K::Text, 1.5f);
        dl->AddLine(ImVec2(228, 113), ImVec2(238, 113), K::Text, 1.5f);
        TipAt(ImVec2(233, 113), 9, "Create GameObject");
        if (ImGui::BeginPopup("##hier_add_popup"))
        {
            DrawCreateObjectMenuItems(doc.selectedId);
            ImGui::EndPopup();
        }

        IcoX(dl, ImVec2(249, 113), 4.5f, K::Label);
        TipAt(ImVec2(25, 113), 9, "Hierarchy - all objects in the scene");
        TipAt(ImVec2(249, 113), 9, "Close panel");

        // search box
        ImGui::SetCursorScreenPos(ImVec2(18, 133));
        ImGui::SetNextItemWidth(235);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(27, 4.5f));
        ImGui::InputTextWithHint("##search", "Search...", g_search, IM_ARRAYSIZE(g_search));
        ImGui::PopStyleVar();
        IcoSearch(dl, ImVec2(30, 144.5f), K::Dim);
        ImGui::SetCursorScreenPos(ImVec2(234, 136));
        if (ImGui::InvisibleButton("##clr", ImVec2(18, 18))) g_search[0] = 0;
        IcoX(dl, ImVec2(243, 145), 4.0f, K::Label, 1.3f);
        TipAt(ImVec2(30, 144.5f), 9, "Search objects");
        TipAt(ImVec2(243, 145), 9, "Clear search");

        // tree
        const bool filtering = g_search[0] != 0;
        const std::vector<ob::HierarchyRow> rows = ob::BuildHierarchyRows(doc, g_search, g_sceneRootOpen);
        const float rowH = 23.5f;
        const float listTop = 163.0f;
        const float listBottom = 684.0f + ey;
        const float viewH = ImMax(1.0f, listBottom - listTop);
        const float maxScroll = ImMax(0.0f, (float)rows.size() * rowH + 8.0f - viewH);
        if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y >= listTop)
            g_hierScroll = ImClamp(g_hierScroll - ImGui::GetIO().MouseWheel * rowH * 2.0f, 0.0f, maxScroll);
        g_hierScroll = ImClamp(g_hierScroll, 0.0f, maxScroll);

        dl->PushClipRect(ImVec2(10, listTop), ImVec2(262, listBottom), true);
        ob::ObjID pendingDeleteId = 0;

        for (int k = 0; k < (int)rows.size(); ++k)
        {
            const ob::HierarchyRow& r = rows[k];
            const float cy = listTop + (k + 0.5f) * rowH - g_hierScroll;
            if (cy + rowH < listTop || cy - rowH > listBottom)
                continue;

            ob::SceneObjectData* obj = (r.id == 0) ? nullptr : ob::FindObj(doc, r.id);
            const char* rowName = obj ? obj->name.c_str() : doc.name.c_str();
            const bool isSelected = (doc.selectedId == r.id);

            const ImVec2 rmin(10, cy - 11.75f), rmax(262, cy + 11.75f);
            ImGui::PushID((int)r.id);

            const float indent = (float)r.level * 14.0f;
            const float ax = 20.0f + indent;
            const float ix = r.hasKids ? (ax + 16.0f) : (ax + 10.0f);
            const float tx = ix + 15.0f;

            // Chevron button FIRST if expandable so it takes click priority over row selection
            if (r.hasKids && !filtering)
            {
                ImGui::SetCursorScreenPos(ImVec2(ax - 9, cy - 11.75f));
                ImGui::InvisibleButton("arr", ImVec2(18, 23.5f));
                if (ImGui::IsItemClicked())
                {
                    if (obj) obj->expanded = !obj->expanded;
                    else g_sceneRootOpen = !g_sceneRootOpen;
                }
            }

            ImGui::SetCursorScreenPos(rmin);
            ImGui::InvisibleButton("row", ImVec2(252, 23.5f));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                doc.selectedId = r.id;
                if (obj && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    BeginRenameObject(r.id);
            }

            if (obj && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                ImGui::SetDragDropPayload("OB_HIER_OBJ", &r.id, sizeof(ob::ObjID));
                ImGui::Text("%s", rowName);
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget())
            {
                dl->AddRect(rmin, rmax, IM_COL32(124, 58, 237, 255), 2.0f, 0, 1.5f);
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("OB_HIER_OBJ"))
                {
                    const ob::ObjID droppedId = *(const ob::ObjID*)payload->Data;
                    if (ob::SetParentPreserveWorld(doc, droppedId, r.id))
                        LogInfo("Reparented object.");
                }
                ImGui::EndDragDropTarget();
            }

            if (ImGui::BeginPopupContextItem("row_ctx"))
            {
                doc.selectedId = r.id;
                if (obj)
                {
                    if (ImGui::MenuItem("Create Empty Child"))
                    {
                        auto* c = ob::CreateEmptyObject(doc, "GameObject", r.id);
                        LogInfo("Created " + c->name);
                    }
                    if (ImGui::BeginMenu("Create 3D Child"))
                    {
                        for (int p = 0; p < ob::PRIM_COUNT; ++p)
                        {
                            if (ImGui::MenuItem(ob::kPrimitiveNames[p]))
                            {
                                auto* c = ob::CreatePrimitiveObject(doc, (ob::PrimitiveKind)p, r.id);
                                LogInfo("Created " + c->name);
                            }
                        }
                        ImGui::EndMenu();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Rename", "F2")) BeginRenameObject(r.id);
                    if (ImGui::MenuItem("Duplicate", "Ctrl+D")) ActionDuplicate();
                    if (ImGui::MenuItem("Copy", "Ctrl+C")) ActionCopy();
                    if (ImGui::MenuItem("Paste as Child", "Ctrl+V", false, !g_clipboard.empty()))
                        ob::PasteSubtree(doc, g_clipboard, r.id, true);
                    ImGui::Separator();
                    if (ImGui::MenuItem("Move Up")) ob::MoveSiblingOrder(doc, r.id, -1);
                    if (ImGui::MenuItem("Move Down")) ob::MoveSiblingOrder(doc, r.id, +1);
                    if (obj->parentId != 0 && ImGui::MenuItem("Unparent to Root"))
                        ob::SetParentPreserveWorld(doc, r.id, 0);
                    ImGui::Separator();
                    if (ImGui::MenuItem("Delete", "Del")) pendingDeleteId = r.id;
                }
                else
                {
                    DrawCreateObjectMenuItems(0);
                    if (!g_clipboard.empty())
                    {
                        ImGui::Separator();
                        if (ImGui::MenuItem("Paste", "Ctrl+V"))
                            ob::PasteSubtree(doc, g_clipboard, 0, true);
                    }
                }
                ImGui::EndPopup();
            }

            // Context actions can resize or erase doc.objs. Reacquire this
            // row before drawing so no pointer survives a vector mutation.
            obj = r.id != 0 ? ob::FindObj(doc, r.id) : nullptr;
            if (r.id != 0 && !obj)
            {
                ImGui::PopID();
                continue;
            }
            rowName = obj ? obj->name.c_str() : doc.name.c_str();

            if (isSelected) dl->AddRectFilled(rmin, rmax, K::Select);
            else if (hov)   dl->AddRectFilled(rmin, rmax, K::Hover);

            if (r.hasKids && !filtering)
            {
                IcoChev(dl, ImVec2(ax, cy), 4.0f, K::Label, r.expanded);
                TipAt(ImVec2(ax, cy), 9, r.expanded ? "Collapse" : "Expand");
            }

            const ImVec2 ic(ix, cy);
            const bool activeInHier = !obj || ob::IsActiveInHierarchy(doc, obj->id);
            const ImU32 textCol = activeInHier ? K::Text : K::Dim;
            if (!obj)
                IcoCube(dl, ic, 7.5f, IM_COL32(196, 201, 216, 255), false);
            else if (obj->hasLight && !obj->hasMesh)
                IcoSun(dl, ic, activeInHier ? IM_COL32(232, 234, 241, 255) : K::Dim);
            else
                IcoCube(dl, ic, 7.5f, activeInHier ? K::Blue : K::Dim, obj->hasMesh);
            TipAt(ic, 9, ObjectTypeLabel(obj));

            if (obj && g_renamingId == r.id)
            {
                ImGui::SetCursorScreenPos(ImVec2(tx - 2.0f, cy - 10.0f));
                ImGui::SetNextItemWidth(256.0f - tx);
                if (g_renameFocus) { ImGui::SetKeyboardFocusHere(); g_renameFocus = false; }
                const bool enter = ImGui::InputText("##rename", g_renameBuf, sizeof(g_renameBuf),
                    ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
                const bool deact = ImGui::IsItemDeactivated();
                const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape);
                if ((enter || deact) && !esc)
                {
                    std::string trimmed = g_renameBuf;
                    if (!trimmed.empty() && trimmed != obj->name)
                    {
                        ob::PushUndo(doc, "Rename GameObject");
                        obj->name = trimmed;
                    }
                    g_renamingId = 0;
                }
                else if (esc)
                {
                    g_renamingId = 0;
                }
            }
            else
            {
                Txt(dl, R14, ImVec2(tx, cy), textCol, rowName);
            }

            ImGui::PopID();
        }

        // Empty-space context menu at bottom of Hierarchy
        const float emptyY = listTop + (float)rows.size() * rowH - g_hierScroll;
        if (emptyY < listBottom)
        {
            ImGui::SetCursorScreenPos(ImVec2(10, ImMax(listTop, emptyY)));
            ImGui::InvisibleButton("##hier_empty", ImVec2(252, ImMax(24.0f, listBottom - ImMax(listTop, emptyY))));
            if (ImGui::BeginPopupContextItem("##hier_empty_ctx"))
            {
                DrawCreateObjectMenuItems(0);
                ImGui::EndPopup();
            }
        }

        if (pendingDeleteId != 0)
            ActionDeleteObject(pendingDeleteId);

        // F2 is an object rename command for the hierarchy. Handling it here
        // prevents presses in unrelated panels from unexpectedly opening an
        // inline text field.
        if (!ImGui::GetIO().WantTextInput && g_renamingId == 0 &&
            ImGui::IsWindowHovered() && ImGui::IsKeyPressed(ImGuiKey_F2, false))
        {
            BeginRenameObject(doc.selectedId);
        }

        dl->PopClipRect();
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Viewport (centre): shows the renderer's texture.
//    Scene tab : free-fly editor camera   (hold RIGHT mouse button: look, W A S D move, Q / E down / up,
//                                           Shift = faster, mouse wheel = speed)
//    Game tab  : looks through the MainCamera object
//    F3 = render statistics,  F4 = open-world demo (terrain + forest, see OblivionWorld.h)
// ----------------------------------------------------------------------------
static ob::FlyCam   g_camSaved;             // restored when leaving the open-world demo
static int          g_vpW = 0, g_vpH = 0;   // viewport size in pixels, requested for the next frame
static bool         g_vpRender = false;     // the current tab shows the 3D view
static bool         g_showStats = false;

struct EditorFrameTiming
{
    float msgMs = 0.0f;
    float updateMs = 0.0f;
    float imguiNewFrameMs = 0.0f;
    float scenePrepMs = 0.0f;
    float rendererMs = 0.0f;
    float editorUiMs = 0.0f;
    float imguiRenderMs = 0.0f;
    float presentMs = 0.0f;
    float totalMs = 0.0f;
};
static EditorFrameTiming g_frameTiming;
static bool         g_gameView = false;     // true = render through the MainCamera object

struct OpenWorldBuildState
{
    enum class Status : uint8_t { Idle, Building, Ready, Failed };

    std::atomic<Status> status{ Status::Idle };
    ob::World world;
    ob::TerrainGrid terrainGrid;
    std::thread worker;
    std::string error; // Published by status with release/acquire ordering.
    bool registeredWithRenderer = false; // Main-thread only.
};

static OpenWorldBuildState g_openWorldBuild;
// F4 may request the open world before it has been registered. Preserve the
// editor camera at the moment the world becomes available instead of applying
// the normal open-world spawn pose during that benchmark transition.
static bool g_openWorldPreserveCameraOnEnable = false;
// When F4 automated benchmark/review requests world activation, position the
// overlook camera on world-ready so sampling starts with landscape in view.
static bool g_openWorldUseBenchmarkOverlookOnEnable = false;
static bool g_openWorldBenchmarkCameraApplied = false;

static void KeepCameraAboveGround(ob::FlyCam& c)
{
    float ground = 0.3f;
    if (g_renderer.WorldEnabled())
    {
        float terrainHeight = 0.0f;
        // Never block the main/editor thread on height-tile file IO. If the tile isn't
        // resident yet, request async load and skip clamping this frame.
        if (g_renderer.TryGroundHeightCached(c.pos.x, c.pos.z, terrainHeight))
            ground = terrainHeight + 1.8f;
        else
            return;
    }
    if (c.pos.y < ground)
    {
        const double lift = static_cast<double>(ground - c.pos.y);
        if (c.hasWorldPosition)
        {
            ob::WorldPosition adjusted = c.worldPosition;
            if (adjusted.AddOffset(ob::Vec3d(0.0, lift, 0.0)))
                c.worldPosition = adjusted;
        }
        c.pos.y = ground;
    }
}

static void SetOpenWorldDemo(bool on)
{
    if (!on)
    {
        g_openWorldPreserveCameraOnEnable = false;
        g_openWorldUseBenchmarkOverlookOnEnable = false;
        g_openWorldBenchmarkCameraApplied = false;
        g_openWorldRequested = false;
        g_renderer.SetWorldVegetationEnabled(true);
        g_renderer.SetSceneObjectsInWorldMode(false);
        g_renderer.SetWaterEnabled(true);  // restore water for non-F4 scenes
        if (g_renderer.WorldEnabled())
        {
            g_renderer.SetWorldEnabled(false);
            g_cam = g_camSaved;
        }
        return;
    }

    g_openWorldRequested = true;
    OpenWorldBuildState::Status status = g_openWorldBuild.status.load(std::memory_order_acquire);
    if (status == OpenWorldBuildState::Status::Idle)
    {
        g_openWorldBuild.status.store(OpenWorldBuildState::Status::Building, std::memory_order_release);
        try
        {
            g_openWorldBuild.worker = std::thread([] {
                try
                {
                    ob::WorldConfig cfg;
                    g_openWorldBuild.world.Build(cfg);
                    g_openWorldBuild.terrainGrid = ob::BuildTerrainGrid(cfg.quads);
                    g_openWorldBuild.status.store(OpenWorldBuildState::Status::Ready, std::memory_order_release);
                }
                catch (const std::exception& error)
                {
                    g_openWorldBuild.error = error.what();
                    g_openWorldBuild.status.store(OpenWorldBuildState::Status::Failed, std::memory_order_release);
                }
                catch (...)
                {
                    g_openWorldBuild.error = "Unknown error while generating the open world";
                    g_openWorldBuild.status.store(OpenWorldBuildState::Status::Failed, std::memory_order_release);
                }
            });
            LogInfo("Generating open world in the background (terrain + forest)...");
        }
        catch (const std::exception& error)
        {
            g_openWorldBuild.error = error.what();
            g_openWorldBuild.status.store(OpenWorldBuildState::Status::Failed, std::memory_order_release);
        }
        return;
    }

    if (status == OpenWorldBuildState::Status::Building)
        return;
    if (status == OpenWorldBuildState::Status::Failed)
    {
        g_openWorldRequested = false;
        LogInfo("Open world failed: " + g_openWorldBuild.error);
        return;
    }

    if (g_openWorldBuild.worker.joinable())
        g_openWorldBuild.worker.join();

    if (!g_openWorldBuild.registeredWithRenderer)
    {
        g_renderer.SetWorld(g_openWorldBuild.world);
        g_renderer.SetHeightField(g_openWorldBuild.world.hf);
        g_renderer.SetTerrainGrid(g_openWorldBuild.terrainGrid);
        g_openWorldBuild.registeredWithRenderer = true;
    }

    if (!g_renderer.SetWorldEnabled(true))
    {
        g_openWorldRequested = false;
        LogInfo("Open world failed: " + g_renderer.Error());
        return;
    }
    g_renderer.SetWorldVegetationEnabled(true);
    g_renderer.SetSceneObjectsInWorldMode(false);
    g_renderer.SetWaterEnabled(false);  // F4 open-world: no water surfaces

    const bool preserveCamera = g_openWorldPreserveCameraOnEnable;
    const bool useBenchmarkOverlook = g_openWorldUseBenchmarkOverlookOnEnable && !g_openWorldBenchmarkCameraApplied;
    g_openWorldPreserveCameraOnEnable = false;
    g_camSaved = g_cam;

    if (useBenchmarkOverlook)
    {
        // Automated F4 benchmark/review: place camera at a deterministic overlook
        // facing the persistent landscape center. No movement after this init.
        const float mid = g_renderer.WorldSize() * 0.5f;
        float centerGround = g_renderer.GroundHeight(mid, mid);
        if (!std::isfinite(centerGround)) centerGround = 0.0f;
        float camX = mid - 90.0f;
        float camZ = mid - 140.0f;
        float camGround = g_renderer.GroundHeight(camX, camZ);
        if (!std::isfinite(camGround)) camGround = centerGround;
        const float camY = (std::max)(camGround + 35.0f, centerGround + 55.0f);
        g_cam.pos = ob::Vec3(camX, camY, camZ);
        ob::WorldPosition worldCameraPosition;
        g_cam.hasWorldPosition = g_openWorldBuild.world.TryGetWorldPosition(
            ob::Vec3d(g_cam.pos.x, g_cam.pos.y, g_cam.pos.z), worldCameraPosition);
        if (g_cam.hasWorldPosition)
            g_cam.worldPosition = worldCameraPosition;
        const float dx = mid - g_cam.pos.x;
        const float dz = mid - g_cam.pos.z;
        const float dy = (centerGround + 8.0f) - g_cam.pos.y;
        g_cam.yaw = std::atan2(dx, dz);
        g_cam.pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
        g_cam.speed = 8.0f;
        g_openWorldBenchmarkCameraApplied = true;
        LogInfo("Open world ready. Benchmark overlook camera positioned for F4.");
    }
    else if (preserveCamera)
    {
        // World activation during F4 must not move or rotate the user's view.
        // Attach the existing editor position to the world's exact coordinate
        // system while keeping its visible local pose, speed and orientation.
        ob::WorldPosition worldCameraPosition;
        if (g_openWorldBuild.world.TryGetWorldPosition(
            ob::Vec3d(g_cam.pos.x, g_cam.pos.y, g_cam.pos.z), worldCameraPosition))
        {
            g_cam.worldPosition = worldCameraPosition;
            g_cam.hasWorldPosition = true;
        }
        else
        {
            g_cam.hasWorldPosition = false;
        }
        LogInfo("Open world ready. Preserved editor camera for F4 free-roam.");
    }
    else
    {
        const float mid = g_renderer.WorldSize() * 0.5f;
        float spawnGround = 0.0f;
        if (!g_renderer.TryGroundHeightCached(mid, mid, spawnGround))
            spawnGround = 0.0f; // don't block on backing-store IO during enable
        g_cam.pos = ob::Vec3(mid, spawnGround + 40.0f, mid);
        ob::WorldPosition worldCameraPosition;
        g_cam.hasWorldPosition = g_openWorldBuild.world.TryGetWorldPosition(
            ob::Vec3d(g_cam.pos.x, g_cam.pos.y, g_cam.pos.z), worldCameraPosition);
        if (g_cam.hasWorldPosition)
            g_cam.worldPosition = worldCameraPosition;
        g_cam.yaw = 0.6f; g_cam.pitch = -0.25f; g_cam.speed = 80.0f;
        LogInfo("Open world ready. Fly with right mouse + W A S D.");
    }
}

static void UpdateOpenWorldBuild()
{
    if (g_openWorldRequested && !g_renderer.WorldEnabled() &&
        g_openWorldBuild.status.load(std::memory_order_acquire) != OpenWorldBuildState::Status::Building)
        SetOpenWorldDemo(true);
}




static void JoinOpenWorldBuild()
{
    if (g_openWorldBuild.worker.joinable())
        g_openWorldBuild.worker.join();
}

// -----------------------------------------------------------------------------
//  F4 4K Asset Benchmark (deterministic, in-engine, frame-stepped; no editor freeze)
// -----------------------------------------------------------------------------
struct Benchmark4KCase
{
    char scene = 'A';
    int count = 1;
    bool useProxy = true;
    int warmupFrames = 30;
    int sampleFrames = 120;
    const char* name = "";
    bool optimizeFoliageAlphaToMask = false; // profile setting: default OFF (preserve authored blend). ON converts eligible foliage to alpha-tested MASK for perf comparison.
};

struct Benchmark4KCameraPose
{
    bool hasWorldPosition = false;
    ob::WorldPosition worldPosition{};
    ob::Vec3 localPosition{};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float movementSpeed = 0.0f;
};

struct Benchmark4KCameraSample
{
    uint32_t sampleIndex = 0;
    Benchmark4KCameraPose pose{};
};

struct Benchmark4KFrameSample
{
    uint32_t frame = 0;             // 0-based sample index in this case
    double cpuMs = 0.0;             // renderer-reported CPU frame ms for this sample
    bool gpuAccepted = false;       // true when GPU timing sample met validity policy
    double gpuMs = 0.0;             // valid GPU ms (only meaningful when gpuAccepted)
    bool gpuTimingAvailable = false;
    uint32_t gpuTimingAgeFrames = 0;
    float gpuRenderTimeMsRaw = 0.0f;
    float gpuShadowMs = 0.0f;
    float gpuSceneMs = 0.0f;
    float gpuPostMs = 0.0f;
    // CPU pass timings (renderer-reported ms)
    float cpuWorldMs = 0.0f;
    float cpuTerrainMs = 0.0f;
    float cpuVegetationMs = 0.0f;
    float cpuShadowMs = 0.0f;
    float cpuHeightStreamingMs = 0.0f;
    float cpuResidencyMs = 0.0f;
    float cpuSubmitMs = 0.0f;
    int drawCalls = 0;
    uint32_t drawCallsIndirect = 0;
    uint64_t triangles = 0;
    uint32_t terrainChunks = 0;
    uint32_t importedInstancedDrawCalls = 0;
    uint32_t importedFallbackDrawCalls = 0;
    uint32_t importedBatches = 0;
    uint32_t importedInstancesSubmitted = 0;
    uint32_t importedInstancesVisible = 0;
    uint32_t importedInstancesRendered = 0;
    uint32_t importedInstancesFrustumCulled = 0;
    uint32_t importedInstancesDistanceCulled = 0;
    uint32_t importedInstancesCapacityCulled = 0;
    uint32_t importedFallbackObjects = 0;
    uint64_t importedRenderedTriangles = 0;
    uint64_t worldInstancesInput = 0;
    uint64_t worldResidentInstances = 0;
    uint32_t worldVisibleInstances = 0;
    uint32_t worldGpuCandidates = 0;
    uint32_t worldGpuCulled = 0;
    uint32_t clodObjectsConsidered = 0;
    uint32_t clodObjectsRendered = 0;
    uint32_t clodObjectsFallback = 0;
    uint32_t clodVisibleClusters = 0;
    uint32_t clodFrustumCulledClusters = 0;
    uint32_t clodSelectedLodLevels = 0;
    uint64_t clodRenderedTriangles = 0;
    uint64_t clodTrianglesAvoided = 0;
    uint32_t clodInstancedObjects = 0;
    float gpuShadowCascadeMs[3] = {};
    uint32_t shadowCasters[3] = {};
    uint32_t shadowDraws[3] = {};
    uint32_t shadowCulledFrustum[3] = {};
    uint32_t shadowCulledTiny[3] = {};
    uint64_t shadowTriangles[3] = {};
    uint32_t shadowLodRootDraws = 0;
    uint32_t hlodRenderedCells = 0;
    uint32_t hlodRenderedBatches = 0;
    uint32_t hlodRenderedDrawCalls = 0;
    uint64_t hlodRenderedTriangles = 0;
    uint32_t hlodFallbackMissing = 0;
    uint32_t hlodFallbackNotReady = 0;
    uint32_t hlodReadyProxies = 0;
    uint32_t hlodPendingBuilds = 0;
    uint64_t textureMemoryBytes = 0;
    uint64_t texturePendingUploadBytes = 0;
    int residentTextureCount = 0;
    int pendingTextureLoads = 0;
    uint32_t missingMaterialTextures = 0;
};

struct Benchmark4KSampleSummary
{
    // CPU frame timing (renderer-reported cpuFrameMs). Units: milliseconds unless noted.
    double avgCpuMs = 0.0;
    double medianCpuMs = 0.0;
    double minCpuMs = 0.0;
    double maxCpuMs = 0.0;
    double p95CpuMs = 0.0;
    double p99CpuMs = 0.0;
    double onePercentLowFpsCpu = 0.0; // 1000 / p99CpuMs (worst 1% by frame time)

    // GPU render timing (D3D11 timestamp query, async). CPU fallback is NEVER used.
    double avgGpuMs = 0.0;
    double medianGpuMs = 0.0;
    double minGpuMs = 0.0;
    double maxGpuMs = 0.0;
    double p95GpuMs = 0.0;
    double p99GpuMs = 0.0;
    double onePercentLowFpsGpu = 0.0; // 1000 / p99GpuMs over valid GPU samples only

    // GPU pass timings over accepted valid GPU samples only (same validity gate as total GPU).
    double avgGpuShadowMs = 0.0, medianGpuShadowMs = 0.0, minGpuShadowMs = 0.0, maxGpuShadowMs = 0.0, p95GpuShadowMs = 0.0, p99GpuShadowMs = 0.0, onePercentLowFpsGpuShadow = 0.0;
    double avgGpuSceneMs = 0.0, medianGpuSceneMs = 0.0, minGpuSceneMs = 0.0, maxGpuSceneMs = 0.0, p95GpuSceneMs = 0.0, p99GpuSceneMs = 0.0, onePercentLowFpsGpuScene = 0.0;
    double avgGpuPostMs = 0.0, medianGpuPostMs = 0.0, minGpuPostMs = 0.0, maxGpuPostMs = 0.0, p95GpuPostMs = 0.0, p99GpuPostMs = 0.0, onePercentLowFpsGpuPost = 0.0;
    uint64_t gpuShadowSamples = 0;
    uint64_t gpuSceneSamples = 0;
    uint64_t gpuPostSamples = 0;

    uint64_t samples = 0;        // CPU samples collected
    uint64_t gpuSamples = 0;     // accepted valid GPU samples
    uint64_t gpuAttemptedSamples = 0;
    uint64_t gpuRejectedSamples = 0;
    uint64_t gpuUnavailableSamples = 0;
    uint64_t gpuStaleSamples = 0;
    uint64_t gpuZeroOrInvalidSamples = 0;
    uint64_t gpuDisjointSamples = 0;     // renderer currently does not expose disjoint counter
    uint64_t gpuReadbackErrorSamples = 0; // renderer currently does not expose readback error counter
    bool gpuDisjointCounterExposed = false;
    uint32_t gpuMaxAcceptedAgeFrames = 8;
};

struct Benchmark4KCaseResult
{
    Benchmark4KCase cfg{};
    bool ok = false;
    std::string error;
    std::string summary;
    uint32_t objectCount = 0;
    uint64_t estTriangles = 0;
    uint32_t uniqueMeshCount = 0;
    Benchmark4KSampleSummary stats{};
    // Raw per-frame samples for this case (CPU always recorded; GPU recorded with validity metadata).
    std::vector<Benchmark4KFrameSample> frameSamples;
    // Last sampled renderer stats snapshot (representative).
    ob::RenderStats lastStats{};
    // Process/DXGI memory sampled at case end (actual OS/driver counters where available).
    uint64_t processMemoryWorkingSetBytes = 0;
    uint64_t processMemoryPrivateBytes = 0;
    bool processMemoryAvailable = false;
    uint64_t dxgiLocalBudgetBytes = 0;
    uint64_t dxgiLocalCurrentUsageBytes = 0;
    bool dxgiMemoryAvailable = false;
    std::string dxgiAdapterName;
    // Texture/material snapshot at end of case.
    uint64_t texResidentBytes = 0;
    uint64_t texBudgetBytes = 0;
    uint64_t texPeakBytes = 0;
    uint64_t texUploadTotal = 0;
    uint32_t texResidentCount = 0;
    uint32_t texPendingLoads = 0;
    uint32_t missingTextures = 0;
    uint32_t pbrMaterialsActive = 0;
    // Progressive mip / visibility / residency evidence.
    uint32_t full4KResident = 0;
    uint32_t partialMipResident = 0;
    uint32_t fallbackOnly = 0;
    uint32_t resident4K = 0;
    uint32_t resident2K = 0;
    uint32_t resident1KOrLess = 0;
    uint32_t mipUpgradesThisFrame = 0;
    uint32_t mipDowngradesThisFrame = 0;
    uint64_t mipUpgradesTotal = 0;
    uint64_t mipDowngradesTotal = 0;
    uint32_t mipDeferredBudget = 0;
    uint32_t mipDeferredMemory = 0;
    uint32_t upgradeQueueDepth = 0;
    uint64_t decodedCpuBytes = 0;
    uint64_t decodedCpuBudgetBytes = 0;
    uint64_t pendingUploadBytes = 0;
    uint64_t pendingUploadBudgetBytes = 0;
    uint32_t visibleTextures = 0;
    uint32_t visibleMaterials = 0;
    uint64_t visibleRequestedBytes = 0;
    uint64_t visibleResidentBytes = 0;
    uint32_t unsupportedPbrTexturePathDraws = 0;
    uint32_t fallbackMaterialBindings = 0;
    uint32_t texturesRequestedThisFrame = 0;
    uint32_t texturesDecodedThisFrame = 0;
    uint32_t texturesUploadedThisFrame = 0;
    uint32_t textureEvictionsTotal = 0;
    uint32_t textureEvictionsThisFrame = 0;
    uint32_t textureUploadsSkippedByBudget = 0;
    uint32_t textureLoadsSkippedBySizeLimit = 0;
    Benchmark4KCameraPose cameraAtCaseStart{};
    Benchmark4KCameraPose cameraAtFirstSample{};
    Benchmark4KCameraPose cameraAtLastSample{};
    std::vector<Benchmark4KCameraSample> cameraSamplePath;
};

struct Benchmark4KMeshLoadJob
{
    std::atomic<bool> complete{ false };
    std::atomic<bool> cancelRequested{ false };
    bool success = false;
    uint64_t sourceFileBytes = 0;
    uint64_t sourceWriteTime = 0;
    double elapsedMs = 0.0;
    std::string error;
    std::string meshPath;
    ob::ImportedObjMesh mesh;
    // CPU-prepared CLOD payload built on the mesh worker (no D3D); uploaded on the
    // render thread at completion. Falls back to the full upload path when absent.
    bool buildClodHierarchy = false;
    bool hasPreparedMesh = false;
    ob::Renderer::PreparedImportedMesh prepared;
    std::string prepareError;
    double prepareMs = 0.0;
};

struct Benchmark4KState
{
    enum class Phase : uint8_t { Idle, LoadingManifest, PreloadingMeshes, Warmup, Sampling, Completed, Cancelled, Failed };
    Phase phase = Phase::Idle;
    bool requested = false;
    bool cancelRequested = false;
    int caseIndex = 0;
    int frameInPhase = 0;
    int preloadMeshIndex = 0;
    bool firstFrameTraceEmitted = false;
    std::string statusLine;
    std::string reportPathTxt;
    std::string reportPathJson;
    std::string tracePath;
    std::string loadingMeshPath;
    std::shared_ptr<Benchmark4KMeshLoadJob> meshLoadJob;
    std::string manifestPath;
    std::string manifestError;
    ob::StressManifest manifest;
    std::vector<Benchmark4KCase> cases;
    std::vector<Benchmark4KCaseResult> results;
    std::vector<ob::SceneObjectData> activeSceneObjects;
    std::vector<ob::SceneObject> activeRenderObjects;
    std::vector<std::string> activeMeshPaths; // unique
    std::vector<double> cpuSamples;
    std::vector<double> gpuSamples;
    std::vector<double> gpuShadowSamples;
    std::vector<double> gpuSceneSamples;
    std::vector<double> gpuPostSamples;
    std::vector<Benchmark4KFrameSample> frameSamples;
    ob::benchstats::GpuSampleValidity gpuValidity{};
    bool restoreOpenWorldRequested = false;
    // Bench scene toggles / metadata
    bool useProxyAssets = true;
    bool restoreWorldEnabled = false;
    bool persistentLandscapeBuilt = false;
    bool landscapeVisible = false;
    bool terrainMaterialApplied = false;
    int previousTerrainMaterialId = 0;
    std::chrono::steady_clock::time_point notificationUntil{};
};

static Benchmark4KState g_bench4k;
static std::atomic<bool> g_benchmark4kMeshWorkerBusy{ false };
static std::thread g_benchmark4kMeshWorker;
static uint64_t g_benchmark4kD3DMessageCursor = 0;
static bool Benchmark4KActive();

// F9 explicitly frames the next inspection view and saves the rendered viewport
// after it settles. Camera movement remains entirely manual at all other times.
static int g_reviewNext = 0;
static int g_reviewPendingFrames = 0;
static int g_reviewCaptures = 0;
static bool g_reviewCaptureFailed = false;
static std::filesystem::path g_reviewDirectory;
static const char* const g_reviewNames[] = {
    "wide_forest", "mature_oak", "pine", "grass_fern", "boulders",
    "mountains", "terrain", "sunlit_surfaces", "shadowed_surfaces", "combined"
};

static void RequestEnvironmentReview()
{
    if (Benchmark4KActive() || !g_bench4k.landscapeVisible ||
        !g_bench4k.persistentLandscapeBuilt || !g_renderer.WorldEnabled() ||
        g_reviewPendingFrames > 0)
    {
        LogInfo("F9 review requires a completed F4 landscape and no pending capture.");
        return;
    }
    if (g_reviewDirectory.empty())
    {
        const auto now = std::time(nullptr);
        std::tm local{};
        localtime_s(&local, &now);
        char stamp[32]{};
        std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local);
        auto base = std::filesystem::path("../docs") / (std::string("RendererVisualReview_") + stamp);
        std::error_code ec;
        for (int suffix = 0; std::filesystem::exists(base, ec) && suffix < 100; ++suffix)
            base = std::filesystem::path("../docs") / (std::string("RendererVisualReview_") + stamp + "_" + std::to_string(suffix + 1));
        if (!std::filesystem::create_directories(base, ec) && ec)
        {
            LogInfo("F9 review directory creation failed: " + ec.message());
            return;
        }
        g_reviewDirectory = base;
    }

    const int view = g_reviewNext;
    const float mid = g_renderer.WorldSize() * 0.5f;
    const char* match = nullptr;
    switch (view)
    {
    case 1: match = "german_oak"; break;
    case 2: match = "pine_tree_a_bark"; break;
    case 3: match = "fern_tall"; break;
    case 4: match = "rock_mossy_boulder"; break;
    case 7: case 8: match = "rock_boulder"; break;
    default: break;
    }
    float tx = mid, tz = mid, ty = 0.0f;
    if (match)
    {
        const ob::SceneObjectData* best = nullptr;
        float distance = (std::numeric_limits<float>::max)();
        for (const auto& o : g_bench4k.activeSceneObjects)
        {
            if (o.name.find(match) == std::string::npos) continue;
            const float dx = o.pos[0] - mid, dz = o.pos[2] - mid;
            const float d = dx * dx + dz * dz;
            if (d < distance) { best = &o; distance = d; }
        }
        if (best)
        {
            tx = best->pos[0]; tz = best->pos[2];
            ty = best->pos[1] + best->scl[1] * (view == 1 ? 8.0f : view == 2 ? 2.8f : view == 3 ? 0.4f : 0.3f);
        }
        else
        {
            LogInfo(std::string("F9 review asset missing: ") + match);
            return;
        }
    }
    else if (view == 5)
    {
        float highest = -FLT_MAX;
        for (int x = -3; x <= 3; ++x)
            for (int z = 2; z <= 5; ++z)
            {
                const float px = mid + x * 220.0f, pz = mid + z * 220.0f;
                const float h = g_renderer.GroundHeight(px, pz);
                if (std::isfinite(h) && h > highest) { highest = h; tx = px; tz = pz; ty = h; }
            }
    }
    else
    {
        tx = mid - (view == 6 ? 85.0f : 50.0f);
        tz = mid - (view == 6 ? 95.0f : 45.0f);
        ty = g_renderer.GroundHeight(tx, tz) + (view == 6 ? 1.0f : 7.0f);
    }

    float side = 0.0f, up = 3.0f, back = 12.0f;
    if (view == 0 || view == 9) { up = 15.0f; back = 48.0f; }
    if (view == 1) { side = 2.0f; up = 1.0f; back = 10.0f; }
    if (view == 2) { side = 1.0f; up = 1.0f; back = 7.0f; }
    if (view == 3) { side = 0.6f; up = 0.8f; back = 2.8f; }
    if (view == 4 || view == 7 || view == 8) { side = view == 8 ? -2.0f : 1.5f; up = 1.2f; back = 4.0f; }
    if (view == 5) { side = mid - tx; up = g_renderer.GroundHeight(mid, mid) + 45.0f - ty; back = tz - mid; }
    if (view == 6) { side = 2.0f; up = 1.8f; back = 5.0f; }
    const ob::Vec3 position(tx + side, ty + up, tz - back);
    const float dx = tx - position.x, dy = ty - position.y, dz = tz - position.z;
    ob::WorldPosition worldPosition;
    const bool hasWorld = g_openWorldBuild.world.TryGetWorldPosition(
        ob::Vec3d(position.x, position.y, position.z), worldPosition);
    g_cam.pos = position;
    g_cam.hasWorldPosition = hasWorld;
    if (hasWorld) g_cam.worldPosition = worldPosition;
    g_cam.yaw = std::atan2(dx, dz);
    g_cam.pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
    g_reviewPendingFrames = 30;
    LogInfo(std::string("F9 review framing: ") + g_reviewNames[view]);
}

static void UpdateEnvironmentReviewCapture()
{
    if (g_reviewPendingFrames <= 0 || --g_reviewPendingFrames != 0) return;
    const auto path = g_reviewDirectory / (std::to_string(g_reviewNext + 1) + "_" + g_reviewNames[g_reviewNext] + ".bmp");
    uint64_t pixels = 0;
    if (ob::review::CaptureColorTargetBmp(g_renderer, path.string().c_str(), pixels))
    {
        ++g_reviewCaptures;
        LogInfo("F9 viewport capture saved: " + path.string());
        g_reviewNext = (g_reviewNext + 1) % 10;
        if (g_reviewNext == 0) g_reviewDirectory.clear();
    }
    else
    {
        g_reviewCaptureFailed = true;
        LogInfo("F9 viewport capture failed: " + path.string());
    }
}


static Benchmark4KCameraPose Benchmark4KCaptureCameraPose(const ob::FlyCam& camera)
{
    Benchmark4KCameraPose pose;
    pose.hasWorldPosition = camera.hasWorldPosition;
    if (camera.hasWorldPosition)
        pose.worldPosition = camera.worldPosition;
    pose.localPosition = camera.pos;
    pose.yaw = camera.yaw;
    pose.pitch = camera.pitch;
    pose.movementSpeed = camera.speed;
    return pose;
}

static void Benchmark4KWriteCameraPoseText(std::ostream& out, const char* label,
    const Benchmark4KCameraPose& pose)
{
    out << label << " yawRad=" << std::setprecision(9) << pose.yaw
        << " pitchRad=" << pose.pitch
        << " speedMps=" << pose.movementSpeed;
    if (pose.hasWorldPosition)
    {
        out << " region=(" << pose.worldPosition.regionX << ","
            << pose.worldPosition.regionY << "," << pose.worldPosition.regionZ << ")"
            << " regionOffset=(" << std::setprecision(17) << pose.worldPosition.local.x << ","
            << pose.worldPosition.local.y << "," << pose.worldPosition.local.z << ")";
    }
    else
    {
        out << " localPosition=(" << std::setprecision(9) << pose.localPosition.x << ","
            << pose.localPosition.y << "," << pose.localPosition.z << ")";
    }
    out << "\n";
}

static void Benchmark4KWriteCameraPoseJson(std::ostream& out, const Benchmark4KCameraPose& pose)
{
    out << "{\"hasWorldPosition\":" << (pose.hasWorldPosition ? "true" : "false")
        << ",\"renderLocalPosition\":[" << std::setprecision(9)
        << pose.localPosition.x << "," << pose.localPosition.y << "," << pose.localPosition.z << "]"
        << ",\"yawRadians\":" << pose.yaw
        << ",\"pitchRadians\":" << pose.pitch
        << ",\"movementSpeedMetersPerSecond\":" << pose.movementSpeed;
    if (pose.hasWorldPosition)
    {
        out << ",\"worldPosition\":{\"region\":["
            << pose.worldPosition.regionX << "," << pose.worldPosition.regionY << ","
            << pose.worldPosition.regionZ << "],\"regionOffset\":[" << std::setprecision(17)
            << pose.worldPosition.local.x << "," << pose.worldPosition.local.y << ","
            << pose.worldPosition.local.z << "]}";
    }
    else
    {
        out << ",\"worldPosition\":null";
    }
    out << "}";
}

static const char* Benchmark4KPhaseName(Benchmark4KState::Phase phase) noexcept
{
    switch (phase)
    {
    case Benchmark4KState::Phase::Idle: return "Idle";
    case Benchmark4KState::Phase::LoadingManifest: return "LoadingManifest";
    case Benchmark4KState::Phase::PreloadingMeshes: return "PreloadingMeshes";
    case Benchmark4KState::Phase::Warmup: return "Warmup";
    case Benchmark4KState::Phase::Sampling: return "Sampling";
    case Benchmark4KState::Phase::Completed: return "Completed";
    case Benchmark4KState::Phase::Cancelled: return "Cancelled";
    case Benchmark4KState::Phase::Failed: return "Failed";
    }
    return "Unknown";
}

static void Benchmark4KTraceD3DMessages(std::ofstream& out)
{
    if (!g_pd3dDevice) return;
    Microsoft::WRL::ComPtr<ID3D11InfoQueue> queue;
    if (FAILED(g_pd3dDevice->QueryInterface(IID_PPV_ARGS(queue.GetAddressOf()))) || !queue)
        return;

    const UINT64 messageCount = queue->GetNumStoredMessages();
    if (g_benchmark4kD3DMessageCursor > messageCount)
        g_benchmark4kD3DMessageCursor = 0;
    for (UINT64 i = g_benchmark4kD3DMessageCursor; i < messageCount; ++i)
    {
        SIZE_T bytes = 0;
        if (FAILED(queue->GetMessage(i, nullptr, &bytes)) || bytes == 0)
            continue;
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
        if (FAILED(queue->GetMessage(i, message, &bytes)))
            continue;
        if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
        {
            const char* description = message->pDescription ? message->pDescription : "(no description)";
            char line[2304]{};
            std::snprintf(line, sizeof(line), "D3D11 severity=%u id=%u description=%s\n",
                static_cast<unsigned>(message->Severity), static_cast<unsigned>(message->ID), description);
            OutputDebugStringA(line);
            out << line;
        }
    }
    g_benchmark4kD3DMessageCursor = messageCount;
}

// Transition-only trace used to preserve the last successful F4 checkpoint.
// This deliberately runs outside the per-frame sampling inner loop except for
// each case's first render/sample and each synchronous mesh load.
static void Benchmark4KTrace(const char* event, const char* detail = nullptr) noexcept
{
    try
    {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const HRESULT removed = g_pd3dDevice ? g_pd3dDevice->GetDeviceRemovedReason() : S_OK;
        const auto& st = g_renderer.Stats();
        PROCESS_MEMORY_COUNTERS_EX mem{};
        mem.cb = sizeof(mem);
        const BOOL haveMem = GetProcessMemoryInfo(
            GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem));
        const size_t displayCase = g_bench4k.cases.empty() ? 0 :
            (std::min)(g_bench4k.cases.size(), static_cast<size_t>((std::max)(0, g_bench4k.caseIndex + 1)));

        char line[2048]{};
        const int count = std::snprintf(line, sizeof(line),
            "%04u-%02u-%02uT%02u:%02u:%02u.%03u phase=%s case=%zu/%zu renderer=%d world=%d deviceRemoved=0x%08lX "
            "draws=%u triangles=%llu textures=%u/%u pendingTex=%d texBytes=%llu worldCells=%u worldGpuBytes=%llu cullGpuBytes=%llu "
            "importedMeshes=%u importedMeshBytes=%llu "
            "workingSet=%llu privateBytes=%llu event=%s detail=%s\n",
            now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
            Benchmark4KPhaseName(g_bench4k.phase), displayCase, g_bench4k.cases.size(),
            g_renderer.Ready() ? 1 : 0, g_renderer.WorldEnabled() ? 1 : 0,
            static_cast<unsigned long>(removed), st.drawCalls, static_cast<unsigned long long>(st.triangles),
            st.residentTextureCount, st.textureCount, st.pendingTextureLoads,
            static_cast<unsigned long long>(st.textureMemoryBytes), st.residentWorldCells,
            static_cast<unsigned long long>(st.worldGpuResidentBytes), static_cast<unsigned long long>(st.gpuCullingBufferBytes),
            g_renderer.ImportedMeshCount(), static_cast<unsigned long long>(g_renderer.ImportedMeshGpuBytes()),
            haveMem ? static_cast<unsigned long long>(mem.WorkingSetSize) : 0ull,
            haveMem ? static_cast<unsigned long long>(mem.PrivateUsage) : 0ull,
            event ? event : "checkpoint", detail ? detail : "");
        if (count <= 0) return;

        OutputDebugStringA(line);
        if (g_bench4k.tracePath.empty()) return;
        std::ofstream out(g_bench4k.tracePath, std::ios::out | std::ios::app);
        if (out)
        {
            out.write(line, (std::min)(static_cast<size_t>(count), sizeof(line) - 1));
            Benchmark4KTraceD3DMessages(out);
            out.flush();
        }
    }
    catch (...)
    {
        // Diagnostics must not alter benchmark execution. The debugger output
        // is a second capture path if file logging itself fails.
        OutputDebugStringA("OBLIVION F4 trace write failed.\n");
    }
}



// Controlled-variant toggles for Phase-One A/B runs. Defaults = optimized path ON
// (CLOD hierarchies with persistent cache, instanced root clusters, shadow LOD).
//   A: OBLIVION_F4_CLOD=0 OBLIVION_F4_SHADOW_LOD=0            (source + original shadow)
//   B: OBLIVION_F4_CLOD=0                                     (source + optimized shadow)
//   C: OBLIVION_F4_SHADOW_LOD=0                               (CLOD + original shadow)
//   D: OBLIVION_F4_INSTANCED_ROOT=0                           (CLOD + opt shadow, per-object only)
//   E: (defaults)                                             (full optimized)
//   F: OBLIVION_F4_ALPHA_MASK=1                               (E + foliage alpha-mask policy)
static bool BenchEnvEnabled(const char* name, bool defaultValue)
{
    char buf[16] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)sizeof(buf));
    if (n == 0) return defaultValue;
    return (buf[0] == '1' || buf[0] == 't' || buf[0] == 'T' || buf[0] == 'y' || buf[0] == 'Y');
}
static bool BenchClodEnabled() { return BenchEnvEnabled("OBLIVION_F4_CLOD", true); }
static bool BenchShadowLodEnabled() { return BenchEnvEnabled("OBLIVION_F4_SHADOW_LOD", true); }
static bool BenchInstancedRootEnabled() { return BenchEnvEnabled("OBLIVION_F4_INSTANCED_ROOT", true); }
static bool BenchAlphaMaskEnabled()
{
    return BenchEnvEnabled("OBLIVION_F4_ALPHA_MASK", false);
}
static const char* BenchVariantName()
{
    const bool clod = BenchClodEnabled();
    const bool shadowLod = BenchShadowLodEnabled();
    const bool instRoot = BenchInstancedRootEnabled();
    if (!clod && !shadowLod) return "A_source_original_shadow";
    if (!clod) return "B_source_optimized_shadow";
    if (!shadowLod) return "C_clod_original_shadow";
    if (!instRoot) return "D_clod_optimized_shadow_perobject";
    return BenchAlphaMaskEnabled() ? "F_full_optimized_alphamask" : "E_full_optimized";
}
static const char* BenchClodBuildPolicy()
{
    return BenchClodEnabled() ? "full-hierarchy+persistent-cache" : "source-only-variant";
}

static std::vector<Benchmark4KCase> MakeDefaultBenchmark4KCases()
{
    // All cases keep one persistent imported landscape resident. The live editor
    // camera is user controlled throughout; case boundaries never move it.
    // Count is nominal metadata; actual populated object count comes from BuildPersistent4KLandscape().
    // Nominal metadata only; actual count is deterministic from BuildPersistent4KLandscape().
    constexpr int kLandscapeObjects = 1;
    // Alpha policy profile (default OFF = preserve authored blend/material/alpha behavior).
    // Enable only for explicit controlled A/B runs: set OBLIVION_F4_ALPHA_MASK=1.
    static char s_names[2][10][40];
    static bool s_namesInit[2] = { false, false };
    const bool alphaMask = []() {
        char buf[16] = {};
        const DWORD n = GetEnvironmentVariableA("OBLIVION_F4_ALPHA_MASK", buf, (DWORD)sizeof(buf));
        return (n > 0 && (buf[0] == '1' || buf[0] == 't' || buf[0] == 'T' || buf[0] == 'y' || buf[0] == 'Y'));
    }();
    const int slot = alphaMask ? 1 : 0;
    if (!s_namesInit[slot]) {
        const char* suffix = alphaMask ? "_alphamask" : "";
        for (int i = 0; i < 10; ++i) std::snprintf(s_names[slot][i], sizeof(s_names[slot][i]), "%c_user_view_%d%s", char('A' + i), i + 1, suffix);
        s_namesInit[slot] = true;
    }
    return {
        { 'A', kLandscapeObjects, true, 20, 90,  s_names[slot][0], alphaMask },
        { 'B', kLandscapeObjects, true, 20, 90,  s_names[slot][1], alphaMask },
        { 'C', kLandscapeObjects, true, 20, 90,  s_names[slot][2], alphaMask },
        { 'D', kLandscapeObjects, true, 20, 90,  s_names[slot][3], alphaMask },
        { 'E', kLandscapeObjects, true, 20, 90,  s_names[slot][4], alphaMask },
        { 'F', kLandscapeObjects, true, 30, 120, s_names[slot][5], alphaMask },
        { 'G', kLandscapeObjects, true, 30, 120, s_names[slot][6], alphaMask },
        { 'H', kLandscapeObjects, true, 30, 120, s_names[slot][7], alphaMask },
        { 'I', kLandscapeObjects, true, 30, 120, s_names[slot][8], alphaMask },
        { 'J', kLandscapeObjects, true, 30, 120, s_names[slot][9], alphaMask },
    };
}

static bool Benchmark4KNotificationVisible()
{
    if (Benchmark4KActive()) return true;
    const auto phase = g_bench4k.phase;
    const bool terminal = phase == Benchmark4KState::Phase::Completed ||
        phase == Benchmark4KState::Phase::Cancelled || phase == Benchmark4KState::Phase::Failed;
    return terminal && std::chrono::steady_clock::now() < g_bench4k.notificationUntil;
}

static void Benchmark4KRestoreEditorState(Benchmark4KState& b)
{
    if (b.restoreWorldEnabled)
    {
        // Restore previous open-world mode without teleporting the camera to spawn.
        g_openWorldRequested = true;
        const auto status = g_openWorldBuild.status.load(std::memory_order_acquire);
        if (status == OpenWorldBuildState::Status::Ready && g_openWorldBuild.registeredWithRenderer)
        {
            if (!g_renderer.WorldEnabled())
                (void)g_renderer.SetWorldEnabled(true); // keep restored camera
        }
        else
        {
            // World was enabled before but is not currently registered/ready. Don't call
            // SetOpenWorldDemo() here because it would reset camera to spawn; keep request
            // flag for a manual retry path and leave world disabled.
            g_openWorldRequested = false;
        }
        b.restoreWorldEnabled = false;
    }
    else if (!g_renderer.WorldEnabled())
    {
        // If F4 was cancelled while it was still preparing a world, restore the
        // pre-existing request state without changing the user's camera.
        g_openWorldRequested = b.restoreOpenWorldRequested;
        if (!b.restoreOpenWorldRequested)
        {
            g_openWorldPreserveCameraOnEnable = false;
            g_openWorldUseBenchmarkOverlookOnEnable = false;
            g_openWorldBenchmarkCameraApplied = false;
        }
    }
}

static void Benchmark4KStop(bool cancelled, const std::string& reason = {})
{
    Benchmark4KTrace(cancelled ? "cleanup-begin-cancelled" : "cleanup-begin");
    if (g_bench4k.meshLoadJob)
        g_bench4k.meshLoadJob->cancelRequested.store(true, std::memory_order_release);
    Benchmark4KRestoreEditorState(g_bench4k);
    if (!g_bench4k.persistentLandscapeBuilt)
    {
        g_bench4k.activeRenderObjects.clear();
        g_bench4k.activeSceneObjects.clear();
        g_bench4k.activeMeshPaths.clear();
    }
    else
    {
        g_bench4k.landscapeVisible = true;
        if (g_renderer.WorldEnabled())
        {
            g_renderer.SetWorldVegetationEnabled(false);
            g_renderer.SetSceneObjectsInWorldMode(true);
        }
    }
    if (!g_bench4k.persistentLandscapeBuilt && g_renderer.WorldEnabled())
    {
        g_renderer.SetWorldVegetationEnabled(true);
        g_renderer.SetSceneObjectsInWorldMode(false);
    }
    g_bench4k.meshLoadJob.reset();
    g_bench4k.loadingMeshPath.clear();
    g_bench4k.cpuSamples.clear();
    g_bench4k.gpuSamples.clear();
    g_bench4k.requested = false;
    g_bench4k.cancelRequested = false;
    g_bench4k.frameInPhase = 0;
    g_bench4k.preloadMeshIndex = 0;
    g_bench4k.firstFrameTraceEmitted = false;
    if (cancelled)
    {
        g_bench4k.phase = Benchmark4KState::Phase::Cancelled;
        g_bench4k.statusLine = reason.empty() ? "Cancelled" : reason;
    }
    else if (!reason.empty())
    {
        g_bench4k.statusLine = reason;
    }
    if (g_bench4k.phase == Benchmark4KState::Phase::Completed ||
        g_bench4k.phase == Benchmark4KState::Phase::Cancelled ||
        g_bench4k.phase == Benchmark4KState::Phase::Failed)
        g_bench4k.notificationUntil = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    Benchmark4KTrace("cleanup-complete", g_bench4k.statusLine.c_str());
}

static std::string Benchmark4KNowStamp()
{
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return std::string(buf);
}

static std::filesystem::path Benchmark4KDocsDir()
{
    namespace fs = std::filesystem;
    // Prefer the repo docs folder when running from OblivionEngine/ working dir.
    const fs::path candidates[] = { fs::path("..") / "docs", fs::path("docs"), fs::path(".") / "docs" };
    for (const auto& c : candidates)
    {
        std::error_code ec;
        if (fs::exists(c, ec) && fs::is_directory(c, ec)) return c;
    }
    std::error_code ec;
    fs::create_directories(fs::path("..") / "docs", ec);
    if (!ec) return fs::path("..") / "docs";
    fs::create_directories(fs::path("docs"), ec);
    return fs::path("docs");
}

static void Benchmark4KStart()
{
    if (g_bench4k.phase == Benchmark4KState::Phase::LoadingManifest ||
        g_bench4k.phase == Benchmark4KState::Phase::PreloadingMeshes ||
        g_bench4k.phase == Benchmark4KState::Phase::Warmup ||
        g_bench4k.phase == Benchmark4KState::Phase::Sampling)
    {
        Benchmark4KTrace("f4-cancel-requested");
        g_bench4k.cancelRequested = true;
        g_bench4k.statusLine = "Cancel requested...";
        return;
    }

    auto keepRenderObjects = std::move(g_bench4k.activeRenderObjects);
    auto keepSceneObjects = std::move(g_bench4k.activeSceneObjects);
    auto keepMeshPaths = std::move(g_bench4k.activeMeshPaths);
    auto keepLandscapeBuilt = g_bench4k.persistentLandscapeBuilt;
    auto keepLandscapeVisible = g_bench4k.landscapeVisible;
    auto keepTerrainMaterialApplied = g_bench4k.terrainMaterialApplied;
    auto keepPreviousTerrainMaterial = g_bench4k.previousTerrainMaterialId;
    g_bench4k = Benchmark4KState{};
    g_bench4k.activeRenderObjects = std::move(keepRenderObjects);
    g_bench4k.activeSceneObjects = std::move(keepSceneObjects);
    g_bench4k.activeMeshPaths = std::move(keepMeshPaths);
    g_bench4k.persistentLandscapeBuilt = keepLandscapeBuilt;
    g_bench4k.landscapeVisible = keepLandscapeVisible;
    g_bench4k.terrainMaterialApplied = keepTerrainMaterialApplied;
    g_bench4k.previousTerrainMaterialId = keepPreviousTerrainMaterial;
    g_bench4k.requested = true;
    g_bench4k.phase = Benchmark4KState::Phase::LoadingManifest;
    g_bench4k.caseIndex = 0;
    g_bench4k.frameInPhase = 0;
    g_bench4k.preloadMeshIndex = 0;
    g_bench4k.manifestPath = "Assets/StressTest/Manifests/stress_runtime_manifest_v2.json";
    g_bench4k.cases = MakeDefaultBenchmark4KCases();
    g_renderer.SetCLODEnabled(BenchClodEnabled());
    g_renderer.SetShadowLODEnabled(BenchShadowLodEnabled());
    g_renderer.SetCLODInstancedRootEnabled(BenchInstancedRootEnabled());
    {
        // Explicit LOD fidelity profile (default 0 = tuned 2.0/3.0px; recorded in reports).
        char lodBuf[32] = {};
        const DWORD lodN = GetEnvironmentVariableA("OBLIVION_F4_LOD_PX", lodBuf, (DWORD)sizeof(lodBuf));
        const double lodPx = lodN > 0 ? std::atof(lodBuf) : 0.0;
        if (lodPx > 0.0)
            g_renderer.SetCLODLodPixelError((float)lodPx, (float)(lodPx * 1.5));
    }
    {
        // Explicit shadow profile (representative vs extreme F4; recorded in reports).
        // Cascades env applied AFTER ChloroLook below (explicit env wins).
        char slodBuf[32] = {};
        const DWORD slodN = GetEnvironmentVariableA("OBLIVION_F4_SHADOW_LOD_M", slodBuf, (DWORD)sizeof(slodBuf));
        const double slodM = slodN > 0 ? std::atof(slodBuf) : 0.0;
        if (slodM > 0.0)
            g_renderer.SetShadowCascade1MaxWorldError((float)slodM);
        char srtBuf[32] = {};
        const DWORD srtN = GetEnvironmentVariableA("OBLIVION_F4_SHADOW_ROOT_TEXELS", srtBuf, (DWORD)sizeof(srtBuf));
        if (srtN > 0)
            g_renderer.SetShadowCascade1RootTexels((float)std::atof(srtBuf));
        char biasBuf[32] = {};
        const DWORD biasN = GetEnvironmentVariableA("OBLIVION_F4_SHADOW_BIAS", biasBuf, (DWORD)sizeof(biasBuf));
        if (biasN > 0)
            g_renderer.SetShadowBiasScale((float)std::atof(biasBuf));
        char pcfBuf[32] = {};
        const DWORD pcfN = GetEnvironmentVariableA("OBLIVION_F4_PCF_RADIUS", pcfBuf, (DWORD)sizeof(pcfBuf));
        if (pcfN > 0)
            g_renderer.SetShadowPcfRadius((float)std::atof(pcfBuf));
        char lmBuf[32] = {};
        const DWORD lmN = GetEnvironmentVariableA("OBLIVION_F4_LEVEL_MIP", lmBuf, (DWORD)sizeof(lmBuf));
        if (lmN > 0)
            g_renderer.SetLevelSolidMipScale((float)std::atof(lmBuf));
        char chloroBuf[32] = {};
        const DWORD chloroN = GetEnvironmentVariableA("OBLIVION_F4_CHLORO", chloroBuf, (DWORD)sizeof(chloroBuf));
        // Quality-first default (video-reference look): ON unless explicitly 0.
        // Applied before explicit ROOT_PX below (explicit env wins).
        if (!(chloroN > 0 && std::atoi(chloroBuf) == 0))
            g_renderer.SetChloroLook(true);
        char rootBuf[32] = {};
        const DWORD rootN = GetEnvironmentVariableA("OBLIVION_F4_ROOT_PX", rootBuf, (DWORD)sizeof(rootBuf));
        if (rootN > 0)
            g_renderer.SetCLODRootImpostorPx((float)std::atof(rootBuf));
        char cascBuf[64] = {};
        const DWORD cascN = GetEnvironmentVariableA("OBLIVION_F4_CASCADES", cascBuf, (DWORD)sizeof(cascBuf));
        float cascD[3] = {};
        if (cascN > 0 && ::sscanf_s(cascBuf, "%f,%f,%f", &cascD[0], &cascD[1], &cascD[2]) == 3)
            g_renderer.SetShadowCascadeDistances(cascD[0], cascD[1], cascD[2]);
        char impBuf[32] = {};
        const DWORD impN = GetEnvironmentVariableA("OBLIVION_F4_IMPOSTOR_PX", impBuf, (DWORD)sizeof(impBuf));
        if (impN > 0)
            g_renderer.SetImpostorPx((float)std::atof(impBuf));
        char pfBuf[32] = {};
        const DWORD pfN = GetEnvironmentVariableA("OBLIVION_F4_PROP_FADE", pfBuf, (DWORD)sizeof(pfBuf));
        if (pfN > 0)
            g_renderer.SetPropFadePx((float)std::atof(pfBuf));
        char gridBuf[32] = {};
        const DWORD gridN = GetEnvironmentVariableA("OBLIVION_F4_GRID", gridBuf, (DWORD)sizeof(gridBuf));
        if (gridN > 0)
            g_renderer.SetSceneGridEnabled(std::atoi(gridBuf) != 0);
        char gpuCullBuf[32] = {};
        const DWORD gpuCullN = GetEnvironmentVariableA("OBLIVION_F4_GPU_CULL", gpuCullBuf, (DWORD)sizeof(gpuCullBuf));
        if (gpuCullN > 0)
            g_renderer.SetGpuCullMode(std::atoi(gpuCullBuf));
    }
    Benchmark4KTrace("f4-variant", BenchVariantName());
    g_bench4k.statusLine = "Loading manifest...";
    g_bench4k.restoreWorldEnabled = g_renderer.WorldEnabled();
    g_bench4k.restoreOpenWorldRequested = g_openWorldRequested;

    if (g_renderer.WorldEnabled())
    {
        g_renderer.SetWorldVegetationEnabled(false);
        g_renderer.SetSceneObjectsInWorldMode(true);
        // Benchmark start should always begin from a valid landscape-facing overlook.
        // Do not move camera during cases; only this start initializes it.
        const float mid = g_renderer.WorldSize() * 0.5f;
        float centerGround = g_renderer.GroundHeight(mid, mid);
        if (!std::isfinite(centerGround)) centerGround = 0.0f;
        float camX = mid - 90.0f;
        float camZ = mid - 140.0f;
        float camGround = g_renderer.GroundHeight(camX, camZ);
        if (!std::isfinite(camGround)) camGround = centerGround;
        const float camY = (std::max)(camGround + 35.0f, centerGround + 55.0f);
        g_cam.pos = ob::Vec3(camX, camY, camZ);
        ob::WorldPosition worldCameraPosition;
        g_cam.hasWorldPosition = g_openWorldBuild.world.TryGetWorldPosition(
            ob::Vec3d(g_cam.pos.x, g_cam.pos.y, g_cam.pos.z), worldCameraPosition);
        if (g_cam.hasWorldPosition) g_cam.worldPosition = worldCameraPosition;
        const float dx = mid - g_cam.pos.x;
        const float dz = mid - g_cam.pos.z;
        const float dy = (centerGround + 8.0f) - g_cam.pos.y;
        g_cam.yaw = std::atan2(dx, dz);
        g_cam.pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
        g_cam.speed = 8.0f;
        g_openWorldBenchmarkCameraApplied = true;
        g_openWorldUseBenchmarkOverlookOnEnable = false;
    }
    else
    {
        // Automated F4 start: place camera at deterministic overlook once world is ready.
        g_openWorldPreserveCameraOnEnable = false;
        g_openWorldUseBenchmarkOverlookOnEnable = true;
        g_openWorldBenchmarkCameraApplied = false;
        g_openWorldRequested = true;
        SetOpenWorldDemo(true);
    }

    const std::string stamp = Benchmark4KNowStamp();
    const auto docs = Benchmark4KDocsDir();
    g_bench4k.reportPathTxt = (docs / ("4KAssetBenchmark_runtime_" + stamp + ".txt")).string();
    g_bench4k.reportPathJson = (docs / ("4KAssetBenchmark_runtime_" + stamp + ".json")).string();
    g_bench4k.tracePath = (docs / ("F4Benchmark_trace_" + stamp + ".log")).string();
    Benchmark4KTrace("benchmark-start-state-captured");
}

static bool Benchmark4KBuildCase(int caseIndex, std::string& error)
{
    error.clear();
    if (caseIndex < 0 || caseIndex >= static_cast<int>(g_bench4k.cases.size())) { error = "Case index out of range"; return false; }
    const Benchmark4KCase& c = g_bench4k.cases[caseIndex];
    char caseDetail[128]{};
    std::snprintf(caseDetail, sizeof(caseDetail), "userCamera=%s objects=%d persistent=1", c.name, c.count);
    Benchmark4KTrace("case-build-begin", caseDetail);
    ob::StressSceneBuildResult built;
    if (!g_bench4k.persistentLandscapeBuilt)
    {
        if (!g_renderer.WorldEnabled())
        {
            error = "Streamed terrain must be ready before creating the persistent F4 landscape";
            return false;
        }
        const float mid = g_renderer.WorldSize() * 0.5f;
        const bool denseForest = []() {
            char buf[16] = {};
            const DWORD n = GetEnvironmentVariableA("OBLIVION_F4_FOREST", buf, (DWORD)sizeof(buf));
            return (n == 0 || std::atoi(buf) != 0); // quality-first default ON; =0 for sparse A/B
        }();
        built = ob::BuildPersistent4KLandscape(g_bench4k.manifest, mid, mid, c.optimizeFoliageAlphaToMask, denseForest);
        if (built.objects.empty())
        {
            error = "Persistent landscape has no renderable objects";
            for (const auto& warning : built.warnings) error += "; " + warning;
            return false;
        }
        if (!built.warnings.empty())
        {
            error = "Persistent landscape asset validation failed: " + built.warnings.front();
            return false;
        }
        // Density/capacity guard: allow dense full-landmass population but fail loudly on runaway counts.
        // (Renderer-side imported-instance buffers are dynamic; this is a scene-build sanity cap.)
        // Keep headroom but avoid runaway overpopulation that can exhaust GPU/CPU memory on this machine.
        const size_t kMaxPersistentLandscapeObjects = denseForest ? 40000u : 12000u; // dense-forest era population
        if (built.objects.size() > kMaxPersistentLandscapeObjects)
        {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "Persistent landscape object count %u exceeded safety cap %u",
                (unsigned)built.objects.size(), (unsigned)kMaxPersistentLandscapeObjects);
            error = buf;
            return false;
        }

        g_bench4k.activeSceneObjects = std::move(built.objects);
        g_bench4k.activeRenderObjects.clear();
        g_bench4k.activeRenderObjects.reserve(g_bench4k.activeSceneObjects.size());
        g_bench4k.activeMeshPaths.clear();
        std::unordered_set<std::string> meshSeen;
        // Ground objects at actual terrain height. One-time case-build step (not per-frame).
        // Uses category-aware footprint sampling + mesh minY bounds to avoid floating/burial on slopes.
        const float worldSize = g_renderer.WorldSize();
        const float worldMin = 2.0f;
        const float worldMax = worldSize - 2.0f;
        float fallbackGround = g_renderer.GroundHeight(mid, mid);
        if (!std::isfinite(fallbackGround)) fallbackGround = 0.0f;

        auto classifyF4 = [](const ob::SceneObjectData& o) -> const char* {
            const std::string& n = o.name; const std::string& m = o.meshAssetPath;
            auto has = [&](const char* s){ return n.find(s)!=std::string::npos || m.find(s)!=std::string::npos; };
            if (has("german_oak")) return "oak";
            if (has("pine_tree")) return "pine";
            if (has("bush_rose")) return "bush_rose";
            if (has("bush_wild_red")) return "bush_wild";
            if (has("grass_clump")) return "grass";
            if (has("fern")) return "fern";
            if (has("fallen_log")) return "log";
            if (has("rock_mossy_boulder")) return "rock_mossy";
            if (has("rock_boulder")) return "rock_boulder";
            if (has("rock_forest_stone")) return "rock_stone";
            return "generic";
        };
        auto boundsMinY = [&](const char* c) -> float {
            if (std::strcmp(c,"oak")==0) return -0.0079f;
            if (std::strcmp(c,"pine")==0) return 0.0f;
            if (std::strcmp(c,"bush_rose")==0) return -0.0027f;
            if (std::strcmp(c,"bush_wild")==0) return 0.0f;
            if (std::strcmp(c,"grass")==0) return -0.0034f;
            if (std::strcmp(c,"fern")==0) return 0.0015f;
            if (std::strcmp(c,"log")==0) return -0.0976f;
            if (std::strcmp(c,"rock_mossy")==0) return -0.0045f;
            if (std::strcmp(c,"rock_boulder")==0) return -0.0005f;
            if (std::strcmp(c,"rock_stone")==0) return -0.0204f;
            return 0.0f;
        };
        auto footprintRadius = [&](const char* c, float s) -> float {
            // conservative horizontal half-extent in world meters (proxy bounds)
            float r = 0.5f * s;
            if (std::strcmp(c,"oak")==0) r = 3.6f * s;
            else if (std::strcmp(c,"pine")==0) r = 2.2f * s;
            else if (std::strcmp(c,"bush_rose")==0) r = 1.5f * s;
            else if (std::strcmp(c,"bush_wild")==0) r = 0.14f * s;
            else if (std::strcmp(c,"grass")==0) r = 0.28f * s;
            else if (std::strcmp(c,"fern")==0) r = 0.55f * s;
            else if (std::strcmp(c,"log")==0) r = 2.2f * s; // long axis sampled separately
            else if (std::strcmp(c,"rock_mossy")==0) r = 0.55f * s;
            else if (std::strcmp(c,"rock_boulder")==0) r = 0.70f * s;
            else if (std::strcmp(c,"rock_stone")==0) r = 0.55f * s;
            return std::clamp(r, 0.1f, 8.0f);
        };
        auto embed = [&](const char* c) -> float {
            if (std::strcmp(c,"oak")==0 || std::strcmp(c,"pine")==0) return 0.05f;
            if (std::strcmp(c,"log")==0) return 0.08f; // sit into soil a bit
            if (std::strcmp(c,"grass")==0 || std::strcmp(c,"fern")==0) return 0.02f;
            if (std::strcmp(c,"rock_boulder")==0 || std::strcmp(c,"rock_mossy")==0 || std::strcmp(c,"rock_stone")==0) return 0.06f;
            return 0.03f;
        };
        auto maxSlopeDeg = [&](const char* c) -> float {
            if (std::strcmp(c,"oak")==0 || std::strcmp(c,"pine")==0) return 28.0f;
            if (std::strcmp(c,"log")==0) return 32.0f;
            if (std::strcmp(c,"grass")==0 || std::strcmp(c,"fern")==0) return 38.0f;
            return 35.0f;
        };

        auto sampleGround = [&](float x, float z) -> float {
            const float h = g_renderer.GroundHeight(x, z);
            return std::isfinite(h) ? h : fallbackGround;
        };
        auto slopeDegAt = [&](float x, float z, float r) -> float {
            const float hC = sampleGround(x, z);
            const float hX1 = sampleGround(x + r, z), hX2 = sampleGround(x - r, z);
            const float hZ1 = sampleGround(x, z + r), hZ2 = sampleGround(x, z - r);
            const float dx = (hX1 - hX2) / (std::max)(0.5f, 2.0f * r);
            const float dz = (hZ1 - hZ2) / (std::max)(0.5f, 2.0f * r);
            return std::atan(std::sqrt(dx * dx + dz * dz)) * 57.2957795f;
        };

        struct PlacedCell { float x=0,z=0,r=0; const char* cat=""; };
        std::vector<PlacedCell> placed;
        placed.reserve(g_bench4k.activeSceneObjects.size());

        for (size_t oi = 0; oi < g_bench4k.activeSceneObjects.size(); ++oi)
        {
            auto& o = g_bench4k.activeSceneObjects[oi];
            if (!o.hasMesh) continue;
            // Keep imported objects inside the actual reduced-world bounds.
            o.pos[0] = std::clamp(o.pos[0], worldMin, worldMax);
            o.pos[2] = std::clamp(o.pos[2], worldMin, worldMax);
            const char* cat = classifyF4(o);
            const float s = std::max(0.01f, o.scl[1]);
            const float r = footprintRadius(cat, s);
            const float minY = boundsMinY(cat) * s;
            const float emb = embed(cat);

            // Deterministic slope/overlap nudge (case-build only). Try small radial offsets.
            float bestX = o.pos[0], bestZ = o.pos[2];
            bool found = false;
            const float maxSlope = maxSlopeDeg(cat);
            for (int attempt = 0; attempt < 12 && !found; ++attempt)
            {
                float ox = 0.0f, oz = 0.0f;
                if (attempt > 0)
                {
                    const float a = (float(attempt) * 2.39996323f) + float(oi % 17) * 0.35f; // golden angle
                    const float d = r * (0.35f + 0.18f * float(attempt));
                    ox = std::cos(a) * d;
                    oz = std::sin(a) * d;
                }
                const float cx = std::clamp(o.pos[0] + ox, worldMin, worldMax);
                const float cz = std::clamp(o.pos[2] + oz, worldMin, worldMax);
                const float slope = slopeDegAt(cx, cz, (std::max)(0.75f, r * 0.5f));
                if (slope > maxSlope) continue;

                bool overlap = false;
                const float minSepBase = (std::strcmp(cat,"oak")==0 || std::strcmp(cat,"pine")==0) ? 2.6f : 0.45f;
                for (const auto& p : placed)
                {
                    if (!p.cat) continue;
                    const bool bothTrees = (std::strcmp(cat,"oak")==0 || std::strcmp(cat,"pine")==0) &&
                                           (std::strcmp(p.cat,"oak")==0 || std::strcmp(p.cat,"pine")==0);
                    const bool bothRocks = (cat[0]=='r' && p.cat[0]=='r');
                    if (!bothTrees && !bothRocks) continue; // only prevent bad same-category overlaps
                    const float dx = cx - p.x;
                    const float dz = cz - p.z;
                    const float minSep = (std::max)(minSepBase, (r + p.r) * (bothTrees ? 0.32f : 0.45f));
                    if (dx*dx + dz*dz < minSep*minSep) { overlap = true; break; }
                }
                if (overlap) continue;
                bestX = cx; bestZ = cz; found = true;
            }
            // If no valid spot found, keep original (deterministic fallback).
            o.pos[0] = bestX; o.pos[2] = bestZ;

            // Footprint-aware grounding: sample center + 4 directions and place base on support.
            const float hC = sampleGround(o.pos[0], o.pos[2]);
            float support = hC;
            if (std::strcmp(cat,"log")==0)
            {
                // Logs are long: sample along forward axis (yaw) and use min support to avoid floating ends.
                const float yawRad = o.rot[1] * 0.0174532925f;
                const float fwdX = std::sin(yawRad), fwdZ = std::cos(yawRad);
                const float len = 3.2f * s;
                float sMin = hC;
                for (int k=-2;k<=2;k++) { float t = (k/2.0f); sMin = (std::min)(sMin, sampleGround(o.pos[0]+fwdX*len*t, o.pos[2]+fwdZ*len*t)); }
                support = sMin; // slight embed handled below
            }
            else
            {
                const float rr = (std::max)(0.6f, r * 0.55f);
                const float h1 = sampleGround(o.pos[0] + rr, o.pos[2]);
                const float h2 = sampleGround(o.pos[0] - rr, o.pos[2]);
                const float h3 = sampleGround(o.pos[0], o.pos[2] + rr);
                const float h4 = sampleGround(o.pos[0], o.pos[2] - rr);
                // Use weighted average biased toward lower points to reduce float without deep burial.
                support = (hC * 2.0f + (std::min)(h1,h2) + (std::min)(h3,h4)) / 4.0f;
            }
            o.pos[1] = support - minY - emb;

            placed.push_back({o.pos[0], o.pos[2], r, cat});

            ob::SceneObject so;
            so.world = ob::TRS(o.pos, o.rot, o.scl);
            so.hasWorldPosition = false;
            so.color = ob::Vec3(o.meshColor[0], o.meshColor[1], o.meshColor[2]);
            so.opacity = o.meshOpacity;
            so.alphaCutoff = o.alphaCutoff;
            so.meshIndex = o.meshIdx;
            so.meshAssetPath = o.meshAssetPath;
            ob::Renderer::MaterialPaths mp;
            mp.albedo = o.materialTexturePath;
            mp.normal = o.materialNormalPath;
            mp.roughness = o.materialRoughnessPath;
            mp.metallic = o.materialMetallicPath;
            mp.ao = o.materialAOPath;
            mp.emissive = o.materialEmissivePath;
            mp.opacity = o.materialOpacityPath;
            mp.roughnessFactor = o.materialRoughness;
            mp.metallicFactor = o.materialMetallic;
            mp.aoStrength = o.materialAO;
            mp.normalScale = o.materialNormalScale;
            mp.emissiveFactor = o.materialEmissive;
            so.matId = g_renderer.ResolvePBRMaterial(mp);
            if (so.matId < 0) so.matId = 0;
            so.cast = o.cast;
            so.recv = o.recv;
            g_bench4k.activeRenderObjects.push_back(so);
            if (!o.meshAssetPath.empty() && meshSeen.insert(o.meshAssetPath).second)
                g_bench4k.activeMeshPaths.push_back(o.meshAssetPath);
        }

        const std::filesystem::path mountainRockTextureRoot =
            std::filesystem::path("Assets") / "Environment" / "Textures" / "rock_face_04_4k";
        ob::Renderer::MaterialPaths terrainPaths;
        terrainPaths.albedo = (mountainRockTextureRoot / "rock_face_04_diff_4k.jpg").string();
        terrainPaths.normal = (mountainRockTextureRoot / "rock_face_04_nor_dx_4k.png").string();
        terrainPaths.roughness = (mountainRockTextureRoot / "rock_face_04_rough_4k.png").string();
        terrainPaths.ao = (mountainRockTextureRoot / "rock_face_04_ao_4k.jpg").string();
        terrainPaths.roughnessFactor = 0.92f;
        terrainPaths.metallicFactor = 0.0f; // natural stone is dielectric, not metal
        terrainPaths.aoStrength = 0.82f;
        const char* terrainMapPaths[] = {
            terrainPaths.albedo.c_str(), terrainPaths.normal.c_str(),
            terrainPaths.roughness.c_str(), terrainPaths.ao.c_str()
        };
        for (const char* mapPath : terrainMapPaths)
        {
            std::error_code mapEc;
            if (!std::filesystem::is_regular_file(mapPath, mapEc) || mapEc)
            {
                error = std::string("Verified 4K mountain PBR texture is missing: ") + mapPath;
                return false;
            }
        }
        const int terrainMaterial = g_renderer.ResolvePBRMaterial(terrainPaths);
        if (terrainMaterial <= 0)
        {
            error = "Could not resolve the 4K mountain rock PBR terrain material";
            return false;
        }
        if (!g_bench4k.terrainMaterialApplied)
        {
            g_bench4k.previousTerrainMaterialId = g_renderer.TerrainMaterialId();
            g_bench4k.terrainMaterialApplied = true;
        }
        const std::filesystem::path groundRoot =
            std::filesystem::path("Assets") / "Environment" / "Textures" / "forrest_ground_01_4k";
        ob::Renderer::MaterialPaths groundPaths;
        groundPaths.albedo = (groundRoot / "forrest_ground_01_diff_4k.jpg").string();
        groundPaths.normal = (groundRoot / "forrest_ground_01_nor_dx_4k.png").string();
        groundPaths.roughness = (groundRoot / "forrest_ground_01_rough_4k.jpg").string();
        groundPaths.ao = (groundRoot / "forrest_ground_01_ao_4k.jpg").string();
        groundPaths.roughnessFactor = 1.0f;
        groundPaths.metallicFactor = 0.0f;
        for (const auto* mapPath : { &groundPaths.albedo, &groundPaths.normal,
                                     &groundPaths.roughness, &groundPaths.ao })
        {
            std::error_code mapEc;
            if (!std::filesystem::is_regular_file(*mapPath, mapEc) || mapEc)
            {
                error = "Missing 4K forest ground PBR texture: " + *mapPath;
                return false;
            }
        }
        const int groundMaterial = g_renderer.ResolvePBRMaterial(groundPaths);
        if (groundMaterial <= 0)
        {
            error = "Could not resolve the 4K forest ground PBR material";
            return false;
        }
        g_renderer.SetTerrainMaterial(terrainMaterial);
        g_renderer.SetTerrainGroundMaterial(groundMaterial);
        g_renderer.SetShadowsEnabled(true);
        g_bench4k.persistentLandscapeBuilt = true;
        g_bench4k.landscapeVisible = true;
        g_renderer.SetWorldVegetationEnabled(false);
        g_renderer.SetSceneObjectsInWorldMode(true);
    }

    if (g_bench4k.activeRenderObjects.empty() || g_bench4k.activeMeshPaths.empty())
    {
        error = "Persistent landscape has no imported meshes to render";
        return false;
    }

    g_bench4k.frameInPhase = 0;
    g_bench4k.preloadMeshIndex = 0;
    g_bench4k.firstFrameTraceEmitted = false;
    g_bench4k.cpuSamples.clear();
    g_bench4k.gpuSamples.clear();
    g_bench4k.gpuShadowSamples.clear();
    g_bench4k.gpuSceneSamples.clear();
    g_bench4k.gpuPostSamples.clear();
    g_bench4k.frameSamples.clear();
    g_bench4k.gpuValidity = {};
    g_bench4k.cpuSamples.reserve((size_t)c.sampleFrames);
    g_bench4k.gpuSamples.reserve((size_t)c.sampleFrames);
    g_bench4k.frameSamples.reserve((size_t)c.sampleFrames);

    // Pre-seed result record.
    Benchmark4KCaseResult r;
    r.cfg = c;
    r.summary = g_bench4k.persistentLandscapeBuilt
        ? "Persistent landscape; sampled with the live user-controlled editor camera"
        : built.summary;
    r.cameraAtCaseStart = Benchmark4KCaptureCameraPose(g_cam);
    r.cameraSamplePath.reserve(static_cast<size_t>(c.sampleFrames));
    r.objectCount = (uint32_t)g_bench4k.activeRenderObjects.size();
    r.uniqueMeshCount = (uint32_t)g_bench4k.activeMeshPaths.size();
    g_bench4k.results.push_back(r);
    Benchmark4KTrace("case-build-complete", caseDetail);
    return true;
}


static Benchmark4KSampleSummary SummarizeBenchmarkSamples(const std::vector<double>& cpuMs,
    const std::vector<double>& gpuMs,
    const std::vector<double>& gpuShadowMs,
    const std::vector<double>& gpuSceneMs,
    const std::vector<double>& gpuPostMs,
    const ob::benchstats::GpuSampleValidity& gpuValidity,
    uint32_t maxGpuAgeFrames)
{
    Benchmark4KSampleSummary s;
    const auto cpu = ob::benchstats::ComputeSampleStats(cpuMs);
    const auto gpu = ob::benchstats::ComputeSampleStats(gpuMs);
    const auto gs = ob::benchstats::ComputeSampleStats(gpuShadowMs);
    const auto gsc = ob::benchstats::ComputeSampleStats(gpuSceneMs);
    const auto gp = ob::benchstats::ComputeSampleStats(gpuPostMs);

    s.avgCpuMs = cpu.avg;
    s.medianCpuMs = cpu.median;
    s.minCpuMs = cpu.min;
    s.maxCpuMs = cpu.max;
    s.p95CpuMs = cpu.p95;
    s.p99CpuMs = cpu.p99;
    s.onePercentLowFpsCpu = cpu.onePercentLowFps;

    s.avgGpuMs = gpu.avg;
    s.medianGpuMs = gpu.median;
    s.minGpuMs = gpu.min;
    s.maxGpuMs = gpu.max;
    s.p95GpuMs = gpu.p95;
    s.p99GpuMs = gpu.p99;
    s.onePercentLowFpsGpu = gpu.onePercentLowFps;

    s.avgGpuShadowMs = gs.avg; s.medianGpuShadowMs = gs.median; s.minGpuShadowMs = gs.min; s.maxGpuShadowMs = gs.max; s.p95GpuShadowMs = gs.p95; s.p99GpuShadowMs = gs.p99; s.onePercentLowFpsGpuShadow = gs.onePercentLowFps; s.gpuShadowSamples = gs.count;
    s.avgGpuSceneMs = gsc.avg; s.medianGpuSceneMs = gsc.median; s.minGpuSceneMs = gsc.min; s.maxGpuSceneMs = gsc.max; s.p95GpuSceneMs = gsc.p95; s.p99GpuSceneMs = gsc.p99; s.onePercentLowFpsGpuScene = gsc.onePercentLowFps; s.gpuSceneSamples = gsc.count;
    s.avgGpuPostMs = gp.avg; s.medianGpuPostMs = gp.median; s.minGpuPostMs = gp.min; s.maxGpuPostMs = gp.max; s.p95GpuPostMs = gp.p95; s.p99GpuPostMs = gp.p99; s.onePercentLowFpsGpuPost = gp.onePercentLowFps; s.gpuPostSamples = gp.count;

    s.samples = cpu.count;
    s.gpuSamples = gpu.count;
    s.gpuAttemptedSamples = gpuValidity.attempted;
    s.gpuRejectedSamples = gpuValidity.rejected;
    s.gpuUnavailableSamples = gpuValidity.unavailable;
    s.gpuStaleSamples = gpuValidity.stale;
    s.gpuZeroOrInvalidSamples = gpuValidity.zeroOrInvalid;
    s.gpuDisjointSamples = gpuValidity.disjoint;
    s.gpuReadbackErrorSamples = gpuValidity.readbackError;
    s.gpuDisjointCounterExposed = gpuValidity.disjointCounterExposed;
    s.gpuMaxAcceptedAgeFrames = maxGpuAgeFrames;
    return s;
}

static std::string Benchmark4KJsonEscape(const std::string& in)
{
    std::string out; out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += c; break;
        }
    }
    return out;
}

static void Benchmark4KWriteReports(const Benchmark4KState& b)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path docsDir = Benchmark4KDocsDir();
    fs::create_directories(docsDir, ec);
    if (ec) throw std::runtime_error("Could not create benchmark report directory: " + ec.message());
    std::ofstream txt(b.reportPathTxt, std::ios::out | std::ios::trunc);
    std::ofstream js(b.reportPathJson, std::ios::out | std::ios::trunc);
    if (!txt) throw std::runtime_error("Could not open benchmark text report: " + b.reportPathTxt);
    if (!js) throw std::runtime_error("Could not open benchmark JSON report: " + b.reportPathJson);
    auto phaseName = [&](Benchmark4KState::Phase p)->const char*{
        switch (p) {
        case Benchmark4KState::Phase::Idle: return "Idle";
        case Benchmark4KState::Phase::LoadingManifest: return "LoadingManifest";
        case Benchmark4KState::Phase::PreloadingMeshes: return "PreloadingMeshes";
        case Benchmark4KState::Phase::Warmup: return "Warmup";
        case Benchmark4KState::Phase::Sampling: return "Sampling";
        case Benchmark4KState::Phase::Completed: return "Completed";
        case Benchmark4KState::Phase::Cancelled: return "Cancelled";
        case Benchmark4KState::Phase::Failed: return "Failed";
        }
        return "Unknown";
    };

    txt << "OBLIVION 4K Asset Benchmark (F4)\n";
    txt << "status=" << phaseName(b.phase) << "\n";
    txt << "manifest=" << b.manifestPath << "\n";
    txt << "manifest_schema=" << b.manifest.schema << "\n";
    txt << "manifest_assets=" << b.manifest.assets.size() << "\n";
    txt << "cases=" << b.results.size() << "/" << b.cases.size() << "\n";
    txt << "persistent_landscape=" << (b.persistentLandscapeBuilt ? "true" : "false") << "\n";
    txt << "persistent_objects=" << b.activeRenderObjects.size() << "\n";
    txt << "terrain_pbr=rock_boulder_4k (albedo, normal, roughness, metallic; tiled terrain material)\n";
    txt << "landscape_assets=german_oak, pine_tree_a_bark/needles, bush_rose, bush_wild_red, grass_clump_high, grass_clump_realistic, rock_boulder, rock_mossy_boulder, rock_forest_stone, fallen_log, fern_tall\n";
    txt << "case_semantics=same persistent terrain and object population; benchmark never changes the live editor camera\n";
    txt << "camera_controls=hold right mouse in the scene viewport to look; W/A/S/D move; E/Q rise/descend; mouse wheel changes speed; Shift gives 4x speed\n";
    txt << "camera_recording=exact world region/local offset (when available), local render position, yaw, pitch and movement speed per sampled frame\n";
    txt << "renderer=OblivionEngine D3D11 FL11\n";
    txt << "gpu_adapter=" << (b.results.empty() ? std::string("unknown") : b.results.front().dxgiAdapterName) << "\n";
    txt << "note=Interactive GUI/editor timing not captured by this headless text report; report contains in-engine measured frame/CPU/GPU/memory stats from benchmark run.\n\n";
    for (size_t i = 0; i < b.results.size(); ++i)
    {
        const auto& r = b.results[i];
        txt << "CASE " << r.cfg.name << " scene=" << r.cfg.scene << " count=" << r.cfg.count
            << " proxy=" << (r.cfg.useProxy ? 1 : 0)
            << " clodBuildPolicy=" << BenchClodBuildPolicy() << " variant=" << BenchVariantName()
            << " lodEnterPx=" << g_renderer.CLODLodEnterPx() << " lodStayPx=" << g_renderer.CLODLodStayPx()
            << " shadowCasc=" << g_renderer.ShadowCascadeDist(0) << "/" << g_renderer.ShadowCascadeDist(1) << "/" << g_renderer.ShadowCascadeDist(2)
            << " shadowLodM=" << g_renderer.ShadowCascade1MaxWorldError() << " shadowRootTex=" << g_renderer.ShadowCascade1RootTexels() << " biasScale=" << g_renderer.ShadowBiasScale() << " pcfRadius=" << g_renderer.ShadowPcfRadius() << " levelMip=" << g_renderer.LevelSolidMipScale() << " gradeSat=" << g_renderer.GradeSaturation() << " gradeContrast=" << g_renderer.GradeContrast() << " clouds=" << g_renderer.CloudAmount() << " coarseDarken=" << (g_renderer.CoarseDarken() ? 1 : 0) << " cutoffScale=" << g_renderer.CutoffScale() << " impostorPx=" << g_renderer.ImpostorPx() << " propFadePx=" << g_renderer.PropFadePx() << " gpuCullMode=" << g_renderer.GpuCullMode() << " forest=" << ([]() { char b[16] = {}; const DWORD nn = GetEnvironmentVariableA("OBLIVION_F4_FOREST", b, (DWORD)sizeof(b)); return (nn == 0 || std::atoi(b) != 0) ? 1 : 0; }()) << " rootImpostorPx=" << g_renderer.CLODRootImpostorPx()
            << " warmup=" << r.cfg.warmupFrames << " samples=" << r.cfg.sampleFrames << "\n";
        txt << "  ok=" << (r.ok ? 1 : 0) << " objects=" << r.objectCount << " uniqueMeshes=" << r.uniqueMeshCount << " estTris=" << r.estTriangles << "\n";
        if (!r.error.empty()) txt << "  error=" << r.error << "\n";
        if (!r.summary.empty()) txt << "  summary=" << r.summary << "\n";
        Benchmark4KWriteCameraPoseText(txt, "  cameraAtCaseStart", r.cameraAtCaseStart);
        Benchmark4KWriteCameraPoseText(txt, "  cameraAtFirstSample", r.cameraAtFirstSample);
        Benchmark4KWriteCameraPoseText(txt, "  cameraAtLastSample", r.cameraAtLastSample);
        txt << "  cameraSamplePathFrames=" << r.cameraSamplePath.size() << "\n";
            txt << "  CPUms avg=" << r.stats.avgCpuMs << " median=" << r.stats.medianCpuMs << " min=" << r.stats.minCpuMs << " max=" << r.stats.maxCpuMs
            << " p95=" << r.stats.p95CpuMs << " p99=" << r.stats.p99CpuMs << " onePercentLowFPS=" << r.stats.onePercentLowFpsCpu
            << " samples=" << r.stats.samples << "\n";
        txt << "  GPUms avg=" << r.stats.avgGpuMs << " median=" << r.stats.medianGpuMs << " min=" << r.stats.minGpuMs << " max=" << r.stats.maxGpuMs
            << " p95=" << r.stats.p95GpuMs << " p99=" << r.stats.p99GpuMs << " onePercentLowFPS=" << r.stats.onePercentLowFpsGpu
            << " validSamples=" << r.stats.gpuSamples << " attempted=" << r.stats.gpuAttemptedSamples
            << " rejected=" << r.stats.gpuRejectedSamples << " unavailable=" << r.stats.gpuUnavailableSamples
            << " stale=" << r.stats.gpuStaleSamples << " zeroOrInvalid=" << r.stats.gpuZeroOrInvalidSamples
            << " disjoint=" << r.stats.gpuDisjointSamples << " readbackError=" << r.stats.gpuReadbackErrorSamples
            << " disjointCounterExposed=" << (r.stats.gpuDisjointCounterExposed ? "true" : "false")
            << " maxAcceptedAgeFrames=" << r.stats.gpuMaxAcceptedAgeFrames << "\n";
        txt << "  GPU-semantics source=D3D11_timestamp_disjoint_query_async cpuFallback=NONE delayedValidPolicy=accept_age<=maxAcceptedAgeFrames disjointSource="
            << (r.stats.gpuDisjointCounterExposed ? "renderer_counter" : "not_exposed_by_RendererStats") << "\n";
        txt << "  drawCalls(actual)=" << r.lastStats.drawCalls << " triangles(actualRendered)=" << r.lastStats.triangles
            << " terrainChunksDrawn=" << r.lastStats.terrainChunksDrawn
            << " importedInstDC=" << r.lastStats.importedInstancedDrawCalls << " importedFallbackDC=" << r.lastStats.importedFallbackDrawCalls
            << " importedBatches=" << r.lastStats.importedBatches << "\n";
        txt << "  clod objects=" << r.lastStats.clodObjectsRendered << "/" << r.lastStats.clodObjectsConsidered
            << " fallback=" << r.lastStats.clodObjectsFallback << " invalid=" << r.lastStats.clodInvalidSelections
            << " visibleClusters=" << r.lastStats.clodVisibleClusters << " instancedObjects=" << r.lastStats.clodInstancedObjects
            << " renderedTris=" << r.lastStats.clodRenderedTriangles << " avoidedTris=" << r.lastStats.clodTrianglesAvoided
            << " srcMeshes=" << r.lastStats.clodSourceMeshes << " cacheHits=" << r.lastStats.clodHierarchiesFromCache
            << " generated=" << r.lastStats.clodHierarchiesGenerated << " invalidHier=" << r.lastStats.clodHierarchiesInvalid
            << " selCpuMs=" << r.lastStats.clodSelectionCpuMs << " maxErrPx=" << r.lastStats.clodMaxScreenSpaceError << "\n";
        txt << "  shadow cascades casters=" << r.lastStats.shadowCasters[0] << "/" << r.lastStats.shadowCasters[1] << "/" << r.lastStats.shadowCasters[2]
            << " draws=" << r.lastStats.shadowDraws[0] << "/" << r.lastStats.shadowDraws[1] << "/" << r.lastStats.shadowDraws[2]
            << " tris=" << r.lastStats.shadowTriangles[0] << "/" << r.lastStats.shadowTriangles[1] << "/" << r.lastStats.shadowTriangles[2]
            << " culledFrustum=" << r.lastStats.shadowCulledFrustum[0] << "/" << r.lastStats.shadowCulledFrustum[1] << "/" << r.lastStats.shadowCulledFrustum[2]
            << " culledTiny=" << r.lastStats.shadowCulledTiny[0] << "/" << r.lastStats.shadowCulledTiny[1] << "/" << r.lastStats.shadowCulledTiny[2]
            << " lodRootDraws=" << r.lastStats.shadowLodRootDraws
            << " gpuMs=" << r.lastStats.gpuShadowCascadeMs[0] << "/" << r.lastStats.gpuShadowCascadeMs[1] << "/" << r.lastStats.gpuShadowCascadeMs[2]
            << " terrainGpuMs=" << r.lastStats.gpuTerrainTimeMs << "\n";
        txt << "  visibility importedSubmitted=" << r.lastStats.importedInstancesSubmitted
            << " importedVisible=" << r.lastStats.importedInstancesVisible
            << " importedRendered=" << r.lastStats.importedInstancesRendered
            << " frustumCulled=" << r.lastStats.importedInstancesFrustumCulled
            << " distanceCulled=" << r.lastStats.importedInstancesDistanceCulled
            << " capacityCulled=" << r.lastStats.importedCulledByCapacity << "\n";
        txt << "  sceneGrid candidates=" << r.lastStats.sceneGridCandidates
            << " cellsVisible=" << r.lastStats.sceneGridCellsVisible
            << " cellsTotal=" << r.lastStats.sceneGridCellsTotal
            << " rebuilds=" << r.lastStats.sceneGridRebuilds
            << " enabled=" << (g_renderer.SceneGridEnabled() ? 1 : 0)
            << " shadowCand=" << r.lastStats.sceneGridShadowCandidates[0] << "/" << r.lastStats.sceneGridShadowCandidates[1] << "/" << r.lastStats.sceneGridShadowCandidates[2]
            << " rebaseHits=" << r.lastStats.rebaseCacheHits << " rebaseRebuilds=" << r.lastStats.rebaseCacheRebuilds
            << " instBufHits=" << r.lastStats.instanceBufferCacheHits << " instBufSavedMB=" << (r.lastStats.instanceBufferCacheSavedBytes / (1024.0 * 1024.0))
            << " gpuCullFrames=" << r.lastStats.gpuCullFrames << " gpuCullOn=" << (g_renderer.GpuCullEnabled() ? 1 : 0) << "\n";
        txt << "  geometry importedRenderedTriangles(actual)=" << r.lastStats.importedRenderedTriangles
            << " importedInstancing=" << (r.lastStats.importedInstancingEnabled ? "ON" : "OFF") << "\n";
        txt << "  processMemory workingSetMB=" << (r.processMemoryWorkingSetBytes / (1024.0*1024.0))
            << " privateMB=" << (r.processMemoryPrivateBytes / (1024.0*1024.0))
            << " available=" << (r.processMemoryAvailable ? "true" : "false") << "\n";
        txt << "  dxgiLocal budgetMB=" << (r.dxgiLocalBudgetBytes / (1024.0*1024.0))
            << " currentUsageMB=" << (r.dxgiLocalCurrentUsageBytes / (1024.0*1024.0))
            << " available=" << (r.dxgiMemoryAvailable ? "true" : "false") << "\n";
        txt << "  engineMemory(est) textureMB=" << (r.lastStats.textureMemoryBytes/(1024.0*1024.0))
            << " renderTargetMB=" << (r.lastStats.renderTargetMemoryBytes/(1024.0*1024.0))
            << " gpuCullingMB=" << (r.lastStats.gpuCullingBufferBytes/(1024.0*1024.0))
            << " worldGpuMB=" << (r.lastStats.worldGpuResidentBytes/(1024.0*1024.0))
            << " semantics=engine_estimates_not_OS_VRAM\n";
        txt << "  rawFrameSamples=" << r.frameSamples.size() << " (see JSON sidecar for per-frame rows)\n";
        txt << "  texResident=" << r.texResidentCount << " texResidentBytes=" << r.texResidentBytes
            << " texBudgetBytes=" << r.texBudgetBytes << " texPeakBytes=" << r.texPeakBytes
            << " texUploadTotal=" << r.texUploadTotal << " texPendingLoads=" << r.texPendingLoads << " missingTextures=" << r.missingTextures << "\n";
        txt << "  matActive=" << r.pbrMaterialsActive << " matTable=" << r.lastStats.materialTableCount
            << " texReqFrame=" << r.lastStats.texturesRequestedThisFrame << " texDecFrame=" << r.lastStats.texturesDecodedThisFrame
            << " texUpFrame=" << r.lastStats.texturesUploadedThisFrame << " texEvictFrame=" << r.lastStats.textureEvictionsThisFrame << "\n";
        txt << "  mip full4K=" << r.full4KResident << " partial=" << r.partialMipResident << " fallbackOnly=" << r.fallbackOnly
            << " res4K=" << r.resident4K << " res2K=" << r.resident2K << " res<=1K=" << r.resident1KOrLess << "\n";
        txt << "  upgrades +=" << r.mipUpgradesThisFrame << "/-=" << r.mipDowngradesThisFrame
            << " total +=" << r.mipUpgradesTotal << "/-=" << r.mipDowngradesTotal
            << " deferBudget=" << r.mipDeferredBudget << " deferMemory=" << r.mipDeferredMemory << " q=" << r.upgradeQueueDepth << "\n";
        txt << "  decodedCPU=" << (double)r.decodedCpuBytes/(1024.0*1024.0) << "MiB/" << (double)r.decodedCpuBudgetBytes/(1024.0*1024.0)
            << "MiB pendingUp=" << (double)r.pendingUploadBytes/(1024.0*1024.0) << "MiB/" << (double)r.pendingUploadBudgetBytes/(1024.0*1024.0) << "MiB\n";
        txt << "  visible tex=" << r.visibleTextures << " mat=" << r.visibleMaterials
            << " req=" << (double)r.visibleRequestedBytes/(1024.0*1024.0) << "MiB res=" << (double)r.visibleResidentBytes/(1024.0*1024.0) << "MiB\n";
        txt << "  unsupportedPbrTexDraws=" << r.unsupportedPbrTexturePathDraws
            << " fallbackMatBindings=" << r.fallbackMaterialBindings
            << " skippedBudget=" << r.textureUploadsSkippedByBudget << " skippedSize=" << r.textureLoadsSkippedBySizeLimit
            << " evictTotal=" << r.textureEvictionsTotal << "\n";
        txt << "\n";
    }

    // Best-effort process/DXGI snapshot for report-level context.
    const auto procMem = ob::benchmem::SampleProcessMemory();
    const auto dxgiMem = ob::benchmem::SampleDxgiAdapterLocalMemory();

    js << "{\n";
    js << "  \"schema\": \"oblivion-f4-benchmark-v2\",\n";
    js << "  \"status\": \"" << phaseName(b.phase) << "\",\n";
    js << "  \"manifest\": \"" << Benchmark4KJsonEscape(b.manifestPath) << "\",\n";
    js << "  \"manifestSchema\": \"" << Benchmark4KJsonEscape(b.manifest.schema) << "\",\n";
    js << "  \"manifestAssets\": " << b.manifest.assets.size() << ",\n";
    js << "  \"persistentLandscape\": " << (b.persistentLandscapeBuilt ? "true" : "false") << ",\n";
    js << "  \"persistentObjects\": " << b.activeRenderObjects.size() << ",\n";
    js << "  \"terrainPbr\": \"rock_boulder_4k\",\n";
    js << "  \"landscapeAssets\": [\"german_oak\", \"pine_tree_a\", \"bush_rose\", \"bush_wild_red\", \"grass_clump_high\", \"grass_clump_realistic\", \"rock_boulder\", \"rock_mossy_boulder\", \"rock_forest_stone\", \"fallen_log\", \"fern_tall\"],\n";
    js << "  \"renderer\": \"OblivionEngine D3D11 FL11\",\n";
    js << "  \"cameraControl\": \"live editor camera; right mouse look, WASD move, E/Q vertical, wheel speed, Shift 4x\",\n";
    js << "  \"metricSemantics\": {\n";
    js << "    \"cpuMs\": \"Renderer-reported CPU frame ms (actual frame timing counter).\",\n";
    js << "    \"gpuMs\": \"D3D11 timestamp-query GPU frame ms (async delayed readback). CPU timing is NEVER substituted for GPU timing.\",\n";
    js << "    \"gpuShadowMs/gpuSceneMs/gpuPostMs\": \"D3D11 timestamp-query pass GPU ms over accepted valid GPU samples only (same validity gate as total gpuMs).\",\n";
    js << "    \"gpuDelayedSamplePolicy\": \"Accept valid samples when gpuTimingAvailable && gpuTimingAgeFrames <= maxAcceptedAgeFrames && gpuRenderTimeMs > 0. Age==0 samples are not required.\",\n";
    js << "    \"gpuDisjointReadbackErrorCounters\": \"Renderer RenderStats does not currently expose disjoint/readback-error counters; reported as unavailable (0) with disjointCounterExposed=false.\",\n";
    js << "    \"onePercentLowFps\": \"1000 / p99_frame_time_ms (worst 1% by frame time / 99th percentile frame time).\",\n";
    js << "    \"rawFrameSamples\": \"Per-frame raw rows in case.rawFrameSamples; stats computed from sampled frames. Includes CPU pass ms, GPU total/pass ms+validity, draw/triangle/terrain/instancing/visibility/world-culling/CLOD/HLOD/texture-residency/missing/pending-upload counters as renderer-reported.\",\n";
    js << "    \"schemaStability\": \"schema=oblivion-f4-benchmark-v2; additive fields may appear but existing field names/meanings remain stable.\",\n";
    js << "    \"trianglesDrawCalls\": \"Actual renderer counters for the frame (not estimates), unless field name says estimate.\",\n";
    js << "    \"visibility\": \"Submitted/visible/rendered/culling counters are actual renderer counters; visible means passed renderer visibility/culling path for that counter.\",\n";
    js << "    \"memory.process\": \"Actual OS process counters (GetProcessMemoryInfo).\",\n";
    js << "    \"memory.dxgi\": \"Actual DXGI adapter local-segment budget/current usage (QueryVideoMemoryInfo) when available.\",\n";
    js << "    \"memory.engineEstimated\": \"Engine-owned/estimated byte counters (textures/RT/GPU culling/height/HLOD/mesh where exposed); not OS/driver total VRAM.\"\n";
    js << "  },\n";
    js << "  \"processMemory\": {\"available\":" << (procMem.available ? "true" : "false") << ",\"workingSetBytes\":" << procMem.workingSetBytes << ",\"privateBytes\":" << procMem.privateBytes << ",\"pagefileBytes\":" << procMem.pagefileBytes << ",\"note\":\"" << Benchmark4KJsonEscape(procMem.note) << "\"},\n";
    js << "  \"dxgiMemory\": {\"available\":" << (dxgiMem.available ? "true" : "false") << ",\"adapterName\":\"" << Benchmark4KJsonEscape(dxgiMem.name) << "\",\"localBudgetBytes\":" << dxgiMem.localBudgetBytes << ",\"localCurrentUsageBytes\":" << dxgiMem.localCurrentUsageBytes << ",\"localAvailableForReservationBytes\":" << dxgiMem.localAvailableForReservationBytes << ",\"localCurrentReservationBytes\":" << dxgiMem.localCurrentReservationBytes << ",\"nonLocalBudgetBytes\":" << dxgiMem.nonLocalBudgetBytes << ",\"nonLocalCurrentUsageBytes\":" << dxgiMem.nonLocalCurrentUsageBytes << ",\"note\":\"" << Benchmark4KJsonEscape(dxgiMem.note) << "\"},\n";
    js << "  \"cases\": [\n";
    for (size_t i = 0; i < b.results.size(); ++i)
    {
        const auto& r = b.results[i];
        js << "    {\n";
        js << "      \"name\": \"" << Benchmark4KJsonEscape(r.cfg.name) << "\",\n";
        js << "      \"scene\": \"" << r.cfg.scene << "\",\n";
        js << "      \"count\": " << r.cfg.count << ",\n";
        js << "      \"proxy\": " << (r.cfg.useProxy ? "true" : "false") << ",\n";
        js << "      \"clodBuildPolicy\": \"" << BenchClodBuildPolicy() << "\",\n";
        js << "      \"variant\": \"" << BenchVariantName() << "\",\n";
        js << "      \"warmupFrames\": " << r.cfg.warmupFrames << ",\n";
        js << "      \"sampleFrames\": " << r.cfg.sampleFrames << ",\n";
        js << "      \"ok\": " << (r.ok ? "true" : "false") << ",\n";
        js << "      \"error\": \"" << Benchmark4KJsonEscape(r.error) << "\",\n";
        js << "      \"objects\": " << r.objectCount << ",\n";
        js << "      \"uniqueMeshes\": " << r.uniqueMeshCount << ",\n";
        js << "      \"estTriangles\": " << r.estTriangles << ",\n";
        js << "      \"avgCpuMs\": " << r.stats.avgCpuMs << ",\n";
        js << "      \"medianCpuMs\": " << r.stats.medianCpuMs << ",\n";
        js << "      \"minCpuMs\": " << r.stats.minCpuMs << ",\n";
        js << "      \"maxCpuMs\": " << r.stats.maxCpuMs << ",\n";
        js << "      \"p95CpuMs\": " << r.stats.p95CpuMs << ",\n";
        js << "      \"p99CpuMs\": " << r.stats.p99CpuMs << ",\n";
        js << "      \"onePercentLowFps\": " << r.stats.onePercentLowFpsCpu << ",\n";
        js << "      \"onePercentLowFpsCpu\": " << r.stats.onePercentLowFpsCpu << ",\n";
        js << "      \"avgGpuMs\": " << r.stats.avgGpuMs << ",\n";
        js << "      \"medianGpuMs\": " << r.stats.medianGpuMs << ",\n";
        js << "      \"minGpuMs\": " << (r.stats.gpuSamples ? r.stats.minGpuMs : 0.0) << ",\n";
        js << "      \"maxGpuMs\": " << r.stats.maxGpuMs << ",\n";
        js << "      \"p95GpuMs\": " << r.stats.p95GpuMs << ",\n";
        js << "      \"p99GpuMs\": " << r.stats.p99GpuMs << ",\n";
        js << "      \"onePercentLowFpsGpu\": " << r.stats.onePercentLowFpsGpu << ",\n";
        js << "      \"gpuSamples\": " << r.stats.gpuSamples << ",\n";
        js << "      \"gpuShadow\": {\"avgMs\":" << r.stats.avgGpuShadowMs << ",\"medianMs\":" << r.stats.medianGpuShadowMs << ",\"minMs\":" << r.stats.minGpuShadowMs << ",\"maxMs\":" << r.stats.maxGpuShadowMs << ",\"p95Ms\":" << r.stats.p95GpuShadowMs << ",\"p99Ms\":" << r.stats.p99GpuShadowMs << ",\"onePercentLowFps\":" << r.stats.onePercentLowFpsGpuShadow << ",\"samples\":" << r.stats.gpuShadowSamples << "},\n";
        js << "      \"gpuScene\": {\"avgMs\":" << r.stats.avgGpuSceneMs << ",\"medianMs\":" << r.stats.medianGpuSceneMs << ",\"minMs\":" << r.stats.minGpuSceneMs << ",\"maxMs\":" << r.stats.maxGpuSceneMs << ",\"p95Ms\":" << r.stats.p95GpuSceneMs << ",\"p99Ms\":" << r.stats.p99GpuSceneMs << ",\"onePercentLowFps\":" << r.stats.onePercentLowFpsGpuScene << ",\"samples\":" << r.stats.gpuSceneSamples << "},\n";
        js << "      \"gpuPost\": {\"avgMs\":" << r.stats.avgGpuPostMs << ",\"medianMs\":" << r.stats.medianGpuPostMs << ",\"minMs\":" << r.stats.minGpuPostMs << ",\"maxMs\":" << r.stats.maxGpuPostMs << ",\"p95Ms\":" << r.stats.p95GpuPostMs << ",\"p99Ms\":" << r.stats.p99GpuPostMs << ",\"onePercentLowFps\":" << r.stats.onePercentLowFpsGpuPost << ",\"samples\":" << r.stats.gpuPostSamples << "},\n";
        js << "      \"gpuSampleStats\": {\n";
        js << "        \"attempted\": " << r.stats.gpuAttemptedSamples << ",\n";
        js << "        \"accepted\": " << r.stats.gpuSamples << ",\n";
        js << "        \"rejected\": " << r.stats.gpuRejectedSamples << ",\n";
        js << "        \"unavailable\": " << r.stats.gpuUnavailableSamples << ",\n";
        js << "        \"stale\": " << r.stats.gpuStaleSamples << ",\n";
        js << "        \"zeroOrInvalid\": " << r.stats.gpuZeroOrInvalidSamples << ",\n";
        js << "        \"disjoint\": " << r.stats.gpuDisjointSamples << ",\n";
        js << "        \"readbackError\": " << r.stats.gpuReadbackErrorSamples << ",\n";
        js << "        \"disjointCounterExposed\": " << (r.stats.gpuDisjointCounterExposed ? "true" : "false") << ",\n";
        js << "        \"maxAcceptedAgeFrames\": " << r.stats.gpuMaxAcceptedAgeFrames << "\n";
        js << "      },\n";
        js << "      \"gpuSemantics\": {\n";
        js << "        \"source\": \"D3D11 timestamp/disjoint query (async DO_NOT_FLUSH polling)\",\n";
        js << "        \"cpuFallbackUsed\": false,\n";
        js << "        \"delayedSamplePolicy\": \"accept valid sample when gpuTimingAvailable && age<=maxAcceptedAgeFrames && gpuRenderTimeMs>0\",\n";
        js << "        \"disjointAndReadbackErrorCounters\": \"" << (r.stats.gpuDisjointCounterExposed ? "exposed" : "not_exposed_by_RendererStats") << "\"\n";
        js << "      },\n";
        js << "      \"memory\": {\n";
        js << "        \"process\": {\"available\":" << (r.processMemoryAvailable ? "true" : "false") << ",\"workingSetBytes\":" << r.processMemoryWorkingSetBytes << ",\"privateBytes\":" << r.processMemoryPrivateBytes << "},\n";
        js << "        \"dxgiAdapterLocal\": {\"available\":" << (r.dxgiMemoryAvailable ? "true" : "false") << ",\"name\":\"" << Benchmark4KJsonEscape(r.dxgiAdapterName) << "\",\"budgetBytes\":" << r.dxgiLocalBudgetBytes << ",\"currentUsageBytes\":" << r.dxgiLocalCurrentUsageBytes << "},\n";
        js << "        \"engineEstimated\": {\"textureMemoryBytesEstimate\":" << r.lastStats.textureMemoryBytes << ",\"textureBudgetBytes\":" << r.lastStats.textureMemoryBudgetBytes << ",\"texturePeakBytesEstimate\":" << r.lastStats.texturePeakMemoryBytes << ",\"renderTargetMemoryBytesEstimate\":" << r.lastStats.renderTargetMemoryBytes << ",\"gpuCullingBufferBytesEstimate\":" << r.lastStats.gpuCullingBufferBytes << ",\"worldGpuResidentBytesEstimate\":" << r.lastStats.worldGpuResidentBytes << ",\"heightGpuMemoryBytesEstimate\":" << r.lastStats.heightGpuMemoryBytes << ",\"texturePendingUploadBytesEstimate\":" << r.lastStats.texturePendingUploadBytes << ",\"textureDecodedCpuBytesEstimate\":" << r.lastStats.textureDecodedCpuBytes << ",\"residentTextureCount\":" << r.lastStats.residentTextureCount << ",\"pendingTextureLoads\":" << r.lastStats.pendingTextureLoads << ",\"missingMaterialTextures\":" << r.lastStats.missingMaterialTextures << ",\"totalTextureLoads\":" << r.lastStats.totalTextureLoads << ",\"hlodCpuCacheBytesEstimate\":" << r.lastStats.hlodCpuCacheBytes << ",\"hlodGpuBytesEstimate\":" << r.lastStats.hlodGpuBytes << ",\"hlodPendingBuilds\":" << r.lastStats.hlodPendingBuilds << ",\"importedMeshCount\":" << g_renderer.ImportedMeshCount() << ",\"importedMeshGpuBytesEstimate\":" << g_renderer.ImportedMeshGpuBytes() << "}\n";
        js << "      },\n";
        js << "      \"visibilityGeometry\": {\n";
        js << "        \"drawCalls\":" << r.lastStats.drawCalls << ",\"drawCallsIndirect\":" << r.lastStats.drawCallsIndirect << ",\"trianglesActualRendered\":" << r.lastStats.triangles << ",\"terrainChunksDrawn\":" << r.lastStats.terrainChunksDrawn
           << ",\"importedInstancesSubmitted\":" << r.lastStats.importedInstancesSubmitted << ",\"importedInstancesVisible\":" << r.lastStats.importedInstancesVisible << ",\"importedInstancesRendered\":" << r.lastStats.importedInstancesRendered
           << ",\"importedInstancesFrustumCulled\":" << r.lastStats.importedInstancesFrustumCulled << ",\"importedInstancesDistanceCulled\":" << r.lastStats.importedInstancesDistanceCulled << ",\"importedInstancesCapacityCulled\":" << r.lastStats.importedCulledByCapacity
           << ",\"importedBatches\":" << r.lastStats.importedBatches << ",\"importedInstancedDrawCalls\":" << r.lastStats.importedInstancedDrawCalls << ",\"importedFallbackDrawCalls\":" << r.lastStats.importedFallbackDrawCalls << ",\"importedFallbackObjects\":" << r.lastStats.importedFallbackObjects
           << ",\"importedRenderedTrianglesActual\":" << r.lastStats.importedRenderedTriangles << ",\"worldInstancesInput\":" << r.lastStats.instances << ",\"worldResidentInstances\":" << r.lastStats.gpuResidentInstances << ",\"worldVisibleInstances\":" << r.lastStats.visibleInstances << ",\"worldGpuCandidateInstances\":" << r.lastStats.gpuCandidateInstances << ",\"worldGpuCulledInstances\":" << r.lastStats.gpuCulledInstances
           << ",\"clodObjectsConsidered\":" << r.lastStats.clodObjectsConsidered << ",\"clodObjectsRendered\":" << r.lastStats.clodObjectsRendered << ",\"clodObjectsFallback\":" << r.lastStats.clodObjectsFallback << ",\"clodVisibleClusters\":" << r.lastStats.clodVisibleClusters << ",\"clodFrustumCulledClusters\":" << r.lastStats.clodFrustumCulledClusters << ",\"clodSelectedLodLevels\":" << r.lastStats.clodSelectedLodLevels << ",\"clodRenderedTriangles\":" << r.lastStats.clodRenderedTriangles << ",\"clodTrianglesAvoided\":" << r.lastStats.clodTrianglesAvoided << ",\"clodInstancedObjects\":" << r.lastStats.clodInstancedObjects << ",\"clodSourceMeshes\":" << r.lastStats.clodSourceMeshes << ",\"clodHierarchiesFromCache\":" << r.lastStats.clodHierarchiesFromCache << ",\"clodHierarchiesGenerated\":" << r.lastStats.clodHierarchiesGenerated << ",\"clodHierarchiesInvalid\":" << r.lastStats.clodHierarchiesInvalid << ",\"shadowCasters0\":" << r.lastStats.shadowCasters[0] << ",\"shadowCasters1\":" << r.lastStats.shadowCasters[1] << ",\"shadowCasters2\":" << r.lastStats.shadowCasters[2] << ",\"shadowDraws0\":" << r.lastStats.shadowDraws[0] << ",\"shadowDraws1\":" << r.lastStats.shadowDraws[1] << ",\"shadowDraws2\":" << r.lastStats.shadowDraws[2] << ",\"shadowTriangles0\":" << r.lastStats.shadowTriangles[0] << ",\"shadowTriangles1\":" << r.lastStats.shadowTriangles[1] << ",\"shadowTriangles2\":" << r.lastStats.shadowTriangles[2] << ",\"shadowCulledFrustum0\":" << r.lastStats.shadowCulledFrustum[0] << ",\"shadowCulledFrustum1\":" << r.lastStats.shadowCulledFrustum[1] << ",\"shadowCulledFrustum2\":" << r.lastStats.shadowCulledFrustum[2] << ",\"shadowCulledTiny0\":" << r.lastStats.shadowCulledTiny[0] << ",\"shadowCulledTiny1\":" << r.lastStats.shadowCulledTiny[1] << ",\"shadowCulledTiny2\":" << r.lastStats.shadowCulledTiny[2] << ",\"shadowLodRootDraws\":" << r.lastStats.shadowLodRootDraws << ",\"gpuShadowCascadeMs0\":" << r.lastStats.gpuShadowCascadeMs[0] << ",\"gpuShadowCascadeMs1\":" << r.lastStats.gpuShadowCascadeMs[1] << ",\"gpuShadowCascadeMs2\":" << r.lastStats.gpuShadowCascadeMs[2] << ",\"gpuTerrainMs\":" << r.lastStats.gpuTerrainTimeMs
           << ",\"hlodRenderedCells\":" << r.lastStats.hlodRenderedCells << ",\"hlodRenderedBatches\":" << r.lastStats.hlodRenderedBatches << ",\"hlodRenderedDrawCalls\":" << r.lastStats.hlodRenderedDrawCalls << ",\"hlodRenderedTriangles\":" << r.lastStats.hlodRenderedTriangles << ",\"hlodFallbackMissing\":" << r.lastStats.hlodFallbackMissing << ",\"hlodFallbackNotReady\":" << r.lastStats.hlodFallbackNotReady << ",\"hlodReadyProxies\":" << r.lastStats.hlodReadyProxies << ",\"hlodPendingBuilds\":" << r.lastStats.hlodPendingBuilds
           << ",\"geometryCountersSemantics\":\"actual rendered counters from renderer stats; imported* are submitted/visible/rendered split; triangles are actual rendered triangle counters; LOD/HLOD counters are renderer-reported actual counters\"\n";
        js << "      },\n";
        js << "      \"drawCalls\": " << r.lastStats.drawCalls << ",\n";
        js << "      \"triangles\": " << r.lastStats.triangles << ",\n";
        js << "      \"terrainChunksDrawn\": " << r.lastStats.terrainChunksDrawn << ",\n";
        js << "      \"importedInstancedDrawCalls\": " << r.lastStats.importedInstancedDrawCalls << ",\n";
        js << "      \"importedFallbackDrawCalls\": " << r.lastStats.importedFallbackDrawCalls << ",\n";
        js << "      \"importedBatches\": " << r.lastStats.importedBatches << ",\n";
        js << "      \"importedInstancesSubmitted\": " << r.lastStats.importedInstancesSubmitted << ",\n";
        js << "      \"importedInstancesVisible\": " << r.lastStats.importedInstancesVisible << ",\n";
        js << "      \"importedInstancesRendered\": " << r.lastStats.importedInstancesRendered << ",\n";
        js << "      \"importedInstancesFrustumCulled\": " << r.lastStats.importedInstancesFrustumCulled << ",\n";
        js << "      \"importedInstancesDistanceCulled\": " << r.lastStats.importedInstancesDistanceCulled << ",\n";
        js << "      \"importedInstancesCapacityCulled\": " << r.lastStats.importedCulledByCapacity << ",\n";
        js << "      \"importedRenderedTrianglesActual\": " << r.lastStats.importedRenderedTriangles << ",\n";
        js << "      \"counterSemantics\": {\n";
        js << "        \"triangles\": \"actual rendered triangles (renderer counter)\",\n";
        js << "        \"importedRenderedTrianglesActual\": \"actual rendered triangles from imported path\",\n";
        js << "        \"drawCalls\": \"actual draw calls submitted this frame (renderer counter)\",\n";
        js << "        \"importedInstances*\": \"actual submitted/visible/rendered/culling counters (renderer)\",\n";
        js << "        \"residentTextureMemoryBytes\": \"engine-estimated resident texture bytes\",\n";
        js << "        \"processMemory*\": \"actual OS process counters from GetProcessMemoryInfo when available\",\n";
        js << "        \"dxgiLocal*\": \"actual DXGI adapter local memory counters when available\"\n";
        js << "      },\n";
        js << "      \"processMemoryWorkingSetBytes\": " << r.processMemoryWorkingSetBytes << ",\n";
        js << "      \"processMemoryPrivateBytes\": " << r.processMemoryPrivateBytes << ",\n";
        js << "      \"processMemoryAvailable\": " << (r.processMemoryAvailable ? "true" : "false") << ",\n";
        js << "      \"dxgiLocalBudgetBytes\": " << r.dxgiLocalBudgetBytes << ",\n";
        js << "      \"dxgiLocalCurrentUsageBytes\": " << r.dxgiLocalCurrentUsageBytes << ",\n";
        js << "      \"dxgiMemoryAvailable\": " << (r.dxgiMemoryAvailable ? "true" : "false") << ",\n";
        js << "      \"dxgiAdapterName\": \"" << Benchmark4KJsonEscape(r.dxgiAdapterName) << "\",\n";
        js << "      \"engineMemoryEstimated\": {\n";
        js << "        \"textureMemoryBytes\": " << r.lastStats.textureMemoryBytes << ",\n";
        js << "        \"textureBudgetBytes\": " << r.lastStats.textureMemoryBudgetBytes << ",\n";
        js << "        \"renderTargetMemoryBytes\": " << r.lastStats.renderTargetMemoryBytes << ",\n";
        js << "        \"gpuCullingBufferBytes\": " << r.lastStats.gpuCullingBufferBytes << ",\n";
        js << "        \"worldGpuResidentBytes\": " << r.lastStats.worldGpuResidentBytes << ",\n";
        js << "        \"heightGpuMemoryBytes\": " << r.lastStats.heightGpuMemoryBytes << ",\n";
        js << "        \"texturePendingUploadBytes\": " << r.lastStats.texturePendingUploadBytes << ",\n";
        js << "        \"textureDecodedCpuBytes\": " << r.lastStats.textureDecodedCpuBytes << ",\n";
        js << "        \"residentTextureCount\": " << r.lastStats.residentTextureCount << ",\n";
        js << "        \"pendingTextureLoads\": " << r.lastStats.pendingTextureLoads << ",\n";
        js << "        \"missingMaterialTextures\": " << r.lastStats.missingMaterialTextures << ",\n";
        js << "        \"hlodCpuCacheBytes\": " << r.lastStats.hlodCpuCacheBytes << ",\n";
        js << "        \"hlodGpuBytes\": " << r.lastStats.hlodGpuBytes << "\n";
        js << "      },\n";
        js << "      \"texResidentBytes\": " << r.texResidentBytes << ",\n";
        js << "      \"texBudgetBytes\": " << r.texBudgetBytes << ",\n";
        js << "      \"texPeakBytes\": " << r.texPeakBytes << ",\n";
        js << "      \"texUploadTotal\": " << r.texUploadTotal << ",\n";
        js << "      \"texResidentCount\": " << r.texResidentCount << ",\n";
        js << "      \"texPendingLoads\": " << r.texPendingLoads << ",\n";
        js << "      \"missingTextures\": " << r.missingTextures << ",\n";
        js << "      \"full4KResident\": " << r.full4KResident << ",\n";
        js << "      \"partialMipResident\": " << r.partialMipResident << ",\n";
        js << "      \"fallbackOnly\": " << r.fallbackOnly << ",\n";
        js << "      \"resident4K\": " << r.resident4K << ",\n";
        js << "      \"resident2K\": " << r.resident2K << ",\n";
        js << "      \"resident1KOrLess\": " << r.resident1KOrLess << ",\n";
        js << "      \"mipUpgradesThisFrame\": " << r.mipUpgradesThisFrame << ",\n";
        js << "      \"mipDowngradesThisFrame\": " << r.mipDowngradesThisFrame << ",\n";
        js << "      \"mipUpgradesTotal\": " << r.mipUpgradesTotal << ",\n";
        js << "      \"mipDowngradesTotal\": " << r.mipDowngradesTotal << ",\n";
        js << "      \"mipDeferredBudget\": " << r.mipDeferredBudget << ",\n";
        js << "      \"mipDeferredMemory\": " << r.mipDeferredMemory << ",\n";
        js << "      \"upgradeQueueDepth\": " << r.upgradeQueueDepth << ",\n";
        js << "      \"decodedCpuBytes\": " << r.decodedCpuBytes << ",\n";
        js << "      \"decodedCpuBudgetBytes\": " << r.decodedCpuBudgetBytes << ",\n";
        js << "      \"pendingUploadBytes\": " << r.pendingUploadBytes << ",\n";
        js << "      \"pendingUploadBudgetBytes\": " << r.pendingUploadBudgetBytes << ",\n";
        js << "      \"visibleTextures\": " << r.visibleTextures << ",\n";
        js << "      \"visibleMaterials\": " << r.visibleMaterials << ",\n";
        js << "      \"visibleRequestedBytes\": " << r.visibleRequestedBytes << ",\n";
        js << "      \"visibleResidentBytes\": " << r.visibleResidentBytes << ",\n";
        js << "      \"unsupportedPbrTexturePathDraws\": " << r.unsupportedPbrTexturePathDraws << ",\n";
        js << "      \"fallbackMaterialBindings\": " << r.fallbackMaterialBindings << ",\n";
        js << "      \"textureUploadsSkippedByBudget\": " << r.textureUploadsSkippedByBudget << ",\n";
        js << "      \"textureLoadsSkippedBySizeLimit\": " << r.textureLoadsSkippedBySizeLimit << ",\n";
        js << "      \"textureEvictionsTotal\": " << r.textureEvictionsTotal << ",\n";
        js << "      \"rawFrameSamples\": [\n";
        for (size_t si = 0; si < r.frameSamples.size(); ++si)
        {
            const auto& s = r.frameSamples[si];
            js << "        {\"frame\":" << s.frame
               << ",\"cpuMs\":" << s.cpuMs
               << ",\"gpuAccepted\":" << (s.gpuAccepted ? "true" : "false")
               << ",\"gpuMs\":" << (s.gpuAccepted ? std::to_string(s.gpuMs) : "null")
               << ",\"gpuTimingAvailable\":" << (s.gpuTimingAvailable ? "true" : "false")
               << ",\"gpuTimingAgeFrames\":" << s.gpuTimingAgeFrames
               << ",\"gpuRenderTimeMsRaw\":" << s.gpuRenderTimeMsRaw
               << ",\"gpuShadowMs\":" << s.gpuShadowMs
               << ",\"gpuSceneMs\":" << s.gpuSceneMs
               << ",\"gpuPostMs\":" << s.gpuPostMs
               << ",\"cpuWorldMs\":" << s.cpuWorldMs
               << ",\"cpuTerrainMs\":" << s.cpuTerrainMs
               << ",\"cpuVegetationMs\":" << s.cpuVegetationMs
               << ",\"cpuShadowMs\":" << s.cpuShadowMs
               << ",\"cpuHeightStreamingMs\":" << s.cpuHeightStreamingMs
               << ",\"cpuResidencyMs\":" << s.cpuResidencyMs
               << ",\"cpuSubmitMs\":" << s.cpuSubmitMs
               << ",\"drawCalls\":" << s.drawCalls
               << ",\"drawCallsIndirect\":" << s.drawCallsIndirect
               << ",\"triangles\":" << s.triangles
               << ",\"terrainChunks\":" << s.terrainChunks
               << ",\"importedInstancedDrawCalls\":" << s.importedInstancedDrawCalls
               << ",\"importedFallbackDrawCalls\":" << s.importedFallbackDrawCalls
               << ",\"importedBatches\":" << s.importedBatches
               << ",\"importedInstancesSubmitted\":" << s.importedInstancesSubmitted
               << ",\"importedInstancesVisible\":" << s.importedInstancesVisible
               << ",\"importedInstancesRendered\":" << s.importedInstancesRendered
               << ",\"importedInstancesFrustumCulled\":" << s.importedInstancesFrustumCulled
               << ",\"importedInstancesDistanceCulled\":" << s.importedInstancesDistanceCulled
               << ",\"importedInstancesCapacityCulled\":" << s.importedInstancesCapacityCulled
               << ",\"importedFallbackObjects\":" << s.importedFallbackObjects
               << ",\"importedRenderedTriangles\":" << s.importedRenderedTriangles
               << ",\"worldInstancesInput\":" << s.worldInstancesInput
               << ",\"worldResidentInstances\":" << s.worldResidentInstances
               << ",\"worldVisibleInstances\":" << s.worldVisibleInstances
               << ",\"worldGpuCandidates\":" << s.worldGpuCandidates
               << ",\"worldGpuCulled\":" << s.worldGpuCulled
               << ",\"clodObjectsConsidered\":" << s.clodObjectsConsidered
               << ",\"clodObjectsRendered\":" << s.clodObjectsRendered
               << ",\"clodObjectsFallback\":" << s.clodObjectsFallback
               << ",\"clodVisibleClusters\":" << s.clodVisibleClusters
               << ",\"clodFrustumCulledClusters\":" << s.clodFrustumCulledClusters
               << ",\"clodSelectedLodLevels\":" << s.clodSelectedLodLevels << ",\"clodRenderedTriangles\":" << s.clodRenderedTriangles << ",\"clodTrianglesAvoided\":" << s.clodTrianglesAvoided << ",\"clodInstancedObjects\":" << s.clodInstancedObjects << ",\"gpuShadowCascadeMs0\":" << s.gpuShadowCascadeMs[0] << ",\"gpuShadowCascadeMs1\":" << s.gpuShadowCascadeMs[1] << ",\"gpuShadowCascadeMs2\":" << s.gpuShadowCascadeMs[2] << ",\"shadowCasters0\":" << s.shadowCasters[0] << ",\"shadowCasters1\":" << s.shadowCasters[1] << ",\"shadowCasters2\":" << s.shadowCasters[2] << ",\"shadowDraws0\":" << s.shadowDraws[0] << ",\"shadowDraws1\":" << s.shadowDraws[1] << ",\"shadowDraws2\":" << s.shadowDraws[2] << ",\"shadowTriangles0\":" << s.shadowTriangles[0] << ",\"shadowTriangles1\":" << s.shadowTriangles[1] << ",\"shadowTriangles2\":" << s.shadowTriangles[2] << ",\"shadowCulledFrustum0\":" << s.shadowCulledFrustum[0] << ",\"shadowCulledFrustum1\":" << s.shadowCulledFrustum[1] << ",\"shadowCulledFrustum2\":" << s.shadowCulledFrustum[2] << ",\"shadowCulledTiny0\":" << s.shadowCulledTiny[0] << ",\"shadowCulledTiny1\":" << s.shadowCulledTiny[1] << ",\"shadowCulledTiny2\":" << s.shadowCulledTiny[2] << ",\"shadowLodRootDraws\":" << s.shadowLodRootDraws
               << ",\"hlodRenderedCells\":" << s.hlodRenderedCells
               << ",\"hlodRenderedBatches\":" << s.hlodRenderedBatches
               << ",\"hlodRenderedDrawCalls\":" << s.hlodRenderedDrawCalls
               << ",\"hlodRenderedTriangles\":" << s.hlodRenderedTriangles
               << ",\"hlodFallbackMissing\":" << s.hlodFallbackMissing
               << ",\"hlodFallbackNotReady\":" << s.hlodFallbackNotReady
               << ",\"hlodReadyProxies\":" << s.hlodReadyProxies
               << ",\"hlodPendingBuilds\":" << s.hlodPendingBuilds
               << ",\"textureMemoryBytes\":" << s.textureMemoryBytes
               << ",\"texturePendingUploadBytes\":" << s.texturePendingUploadBytes
               << ",\"residentTextureCount\":" << s.residentTextureCount
               << ",\"pendingTextureLoads\":" << s.pendingTextureLoads
               << ",\"missingMaterialTextures\":" << s.missingMaterialTextures
               << "}" << (si + 1 < r.frameSamples.size() ? "," : "") << "\n";
        }
        js << "      ],\n";
        js << "      \"camera\": {\n";
        js << "        \"atCaseStart\": ";
        Benchmark4KWriteCameraPoseJson(js, r.cameraAtCaseStart);
        js << ",\n        \"atFirstSample\": ";
        Benchmark4KWriteCameraPoseJson(js, r.cameraAtFirstSample);
        js << ",\n        \"atLastSample\": ";
        Benchmark4KWriteCameraPoseJson(js, r.cameraAtLastSample);
        js << ",\n        \"samplePath\": [";
        for (size_t sample = 0; sample < r.cameraSamplePath.size(); ++sample)
        {
            const auto& cameraSample = r.cameraSamplePath[sample];
            js << (sample == 0 ? "\n" : ",\n") << "          {\"sampleIndex\":"
                << cameraSample.sampleIndex << ",\"pose\":";
            Benchmark4KWriteCameraPoseJson(js, cameraSample.pose);
            js << "}";
        }
        if (!r.cameraSamplePath.empty()) js << "\n        ";
        js << "],\n        \"sampledFrames\": " << r.cameraSamplePath.size() << "\n";
        js << "      }\n";
        js << "    }" << (i + 1 < b.results.size() ? "," : "") << "\n";
    }
    js << "  ]\n";
    js << "}\n";
    txt.flush();
    js.flush();
    if (!txt) throw std::runtime_error("Failed while writing benchmark text report: " + b.reportPathTxt);
    if (!js) throw std::runtime_error("Failed while writing benchmark JSON report: " + b.reportPathJson);
}

static void Benchmark4KFinish(const char* finalStatus)
{
    g_bench4k.statusLine = finalStatus ? finalStatus : "Done";
    if (g_bench4k.phase != Benchmark4KState::Phase::Failed && g_bench4k.phase != Benchmark4KState::Phase::Cancelled)
        g_bench4k.phase = Benchmark4KState::Phase::Completed;
    Benchmark4KTrace("benchmark-complete-before-report", g_bench4k.statusLine.c_str());
    Benchmark4KWriteReports(g_bench4k);
    Benchmark4KTrace("benchmark-report-written");
    Benchmark4KStop(false);
}

static void Benchmark4KFail(const std::string& err)
{
    g_bench4k.phase = Benchmark4KState::Phase::Failed;
    g_bench4k.statusLine = "Failed: " + err;
    Benchmark4KTrace("benchmark-failed", g_bench4k.statusLine.c_str());
    try { Benchmark4KWriteReports(g_bench4k); }
    catch (const std::exception& e) { Benchmark4KTrace("failure-report-exception", e.what()); }
    catch (...) { Benchmark4KTrace("failure-report-unknown-exception"); }
    Benchmark4KStop(false, g_bench4k.statusLine);
}

static void Benchmark4KTick()
{
    if (!g_bench4k.requested) return;
    if (g_bench4k.cancelRequested)
    {
        g_bench4k.phase = Benchmark4KState::Phase::Cancelled;
        g_bench4k.statusLine = "Cancelled by user";
        Benchmark4KTrace("benchmark-cancelled");
        try { Benchmark4KWriteReports(g_bench4k); }
        catch (const std::exception& e) { Benchmark4KTrace("cancel-report-exception", e.what()); }
        catch (...) { Benchmark4KTrace("cancel-report-unknown-exception"); }
        Benchmark4KStop(true, g_bench4k.statusLine);
        return;
    }

    auto renderBenchFrame = [&](bool samplePhase) -> ob::RenderStats
    {
        const bool traceFirstFrame = !g_bench4k.firstFrameTraceEmitted;
        if (traceFirstFrame)
            Benchmark4KTrace("first-frame-render-begin");
        ob::SceneLight light;
        light.dirToSun = ob::Normalize(ob::Vec3(0.32f, 0.86f, 0.38f));
        light.color = ob::Vec3(1.0f, 0.97f, 0.92f);
        light.intensity = 3.0f;
        // F4 renders from the same live camera the editor controls. Neither
        // case transitions nor renderer sampling are allowed to alter its pose.
        const ob::FlyCam cam = g_cam;
        if (samplePhase && g_bench4k.caseIndex >= 0 &&
            g_bench4k.caseIndex < static_cast<int>(g_bench4k.results.size()))
        {
            auto& result = g_bench4k.results[static_cast<size_t>(g_bench4k.caseIndex)];
            Benchmark4KCameraSample sample;
            sample.sampleIndex = static_cast<uint32_t>(result.cameraSamplePath.size());
            sample.pose = Benchmark4KCaptureCameraPose(cam);
            if (result.cameraSamplePath.empty())
                result.cameraAtFirstSample = sample.pose;
            result.cameraAtLastSample = sample.pose;
            result.cameraSamplePath.push_back(sample);
        }
        ob::View view = cam.ToView(60.0f, 0.1f, 5000.0f);
        g_renderer.Render(view, light,
            g_bench4k.activeRenderObjects.empty() ? nullptr : g_bench4k.activeRenderObjects.data(),
            (int)g_bench4k.activeRenderObjects.size(), 1.0f / 60.0f);
        const ob::RenderStats stats = g_renderer.Stats();
        if (traceFirstFrame)
        {
            g_bench4k.firstFrameTraceEmitted = true;
            Benchmark4KTrace("first-frame-render-complete");
        }
        return stats;
    };

    try
    {
        switch (g_bench4k.phase)
        {
    case Benchmark4KState::Phase::LoadingManifest:
    {
        if (!g_renderer.WorldEnabled())
        {
            const auto worldStatus = g_openWorldBuild.status.load(std::memory_order_acquire);
            if (worldStatus == OpenWorldBuildState::Status::Failed)
            {
                Benchmark4KFail("Open-world terrain preparation failed: " + g_openWorldBuild.error);
                return;
            }
            if (worldStatus == OpenWorldBuildState::Status::Idle)
                SetOpenWorldDemo(true);
            else if (worldStatus == OpenWorldBuildState::Status::Ready)
                SetOpenWorldDemo(true);

            if (!g_renderer.WorldEnabled())
            {
                g_bench4k.statusLine = "Preparing persistent streamed terrain...";
                return;
            }
            g_bench4k.restoreWorldEnabled = true;
        }
        g_renderer.SetWorldVegetationEnabled(false);
        g_renderer.SetWaterEnabled(false);  // F4 benchmark: no water surfaces needed
        g_renderer.SetSceneObjectsInWorldMode(true);
        Benchmark4KTrace("manifest-load-begin", g_bench4k.manifestPath.c_str());
        g_bench4k.statusLine = "Loading manifest...";
        std::string err;
        if (!ob::LoadStressManifest(g_bench4k.manifestPath, g_bench4k.manifest, err))
        {
            g_bench4k.manifestError = err;
            Benchmark4KFail("Manifest load failed: " + err);
            return;
        }
        Benchmark4KTrace("manifest-load-complete");
        g_bench4k.phase = Benchmark4KState::Phase::PreloadingMeshes;
        g_bench4k.caseIndex = 0;
        g_bench4k.frameInPhase = 0;
        g_bench4k.preloadMeshIndex = 0;
        g_bench4k.statusLine = "Manifest loaded. Building case 1...";
        {
            std::string cerr;
            if (!Benchmark4KBuildCase(g_bench4k.caseIndex, cerr)) { Benchmark4KFail(cerr); return; }
        }
        // Render one frame for visual feedback / texture streaming warm start.
        renderBenchFrame(false);
        return;
    }
    case Benchmark4KState::Phase::PreloadingMeshes:
    {
        if (g_bench4k.caseIndex >= static_cast<int>(g_bench4k.cases.size()) || g_bench4k.results.empty())
        {
            Benchmark4KFail("Invalid benchmark case state during preload");
            return;
        }
        auto& caseResult = g_bench4k.results.back();
        const auto& c = g_bench4k.cases[g_bench4k.caseIndex];
        if (g_bench4k.preloadMeshIndex < static_cast<int>(g_bench4k.activeMeshPaths.size()))
        {
            const std::string& meshPath = g_bench4k.activeMeshPaths[g_bench4k.preloadMeshIndex];
            g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " preloading mesh " +
                std::to_string(g_bench4k.preloadMeshIndex + 1) + "/" + std::to_string(g_bench4k.activeMeshPaths.size()) +
                " (" + meshPath.substr(meshPath.find_last_of("/\\") == std::string::npos ? 0 : meshPath.find_last_of("/\\") + 1) + ")";
            // One mesh per frame to keep UI responsive.
            if (!g_renderer.HasMeshAsset(meshPath))
            {
                if (!c.useProxy)
                {
                    Benchmark4KFail("Interactive F4 cases must use pre-simplified proxy meshes.");
                    return;
                }

                if (!g_bench4k.meshLoadJob)
                {
                    if (g_benchmark4kMeshWorker.joinable())
                    {
                        if (g_benchmark4kMeshWorkerBusy.load(std::memory_order_acquire))
                        {
                            g_bench4k.statusLine = "Waiting for the previous cancelled mesh load...";
                            renderBenchFrame(false);
                            return;
                        }
                        g_benchmark4kMeshWorker.join();
                    }

                    if (g_benchmark4kMeshWorkerBusy.load(std::memory_order_acquire))
                    {
                        g_bench4k.statusLine = "Waiting for the previous cancelled mesh load...";
                        renderBenchFrame(false);
                        return;
                    }

                    auto job = std::make_shared<Benchmark4KMeshLoadJob>();
                    job->buildClodHierarchy = BenchClodEnabled();
                    bool expected = false;
                    if (!g_benchmark4kMeshWorkerBusy.compare_exchange_strong(
                            expected, true, std::memory_order_acq_rel))
                    {
                        g_bench4k.statusLine = "Waiting for the previous cancelled mesh load...";
                        renderBenchFrame(false);
                        return;
                    }

                    g_bench4k.meshLoadJob = job;
                    g_bench4k.loadingMeshPath = meshPath;
                    try
                    {
                        g_benchmark4kMeshWorker = std::thread([job, meshPath]()
                        {
                            const auto loadStart = std::chrono::steady_clock::now();
                            try
                            {
                                std::error_code sizeError;
                                const uintmax_t sourceBytes = std::filesystem::file_size(meshPath, sizeError);
                                constexpr uint64_t kMaxProxyFileBytes = 160ull * 1024ull * 1024ull;
                                constexpr uint64_t kEstimatedParseMultiplier = 16ull;
                                constexpr uint64_t kMaxEstimatedParseBytes = 3072ull * 1024ull * 1024ull;
                                constexpr uint64_t kSystemReserveBytes = 256ull * 1024ull * 1024ull;
                                if (sizeError)
                                {
                                    job->error = "Could not stat proxy OBJ: " + sizeError.message();
                                }
                                else if (sourceBytes > kMaxProxyFileBytes ||
                                    sourceBytes > kMaxEstimatedParseBytes / kEstimatedParseMultiplier)
                                {
                                    job->error = "Proxy OBJ exceeds the F4 CPU parse budget (160 MiB source / 3.0 GiB estimated working set).";
                                }
                                else
                                {
                                    job->sourceFileBytes = static_cast<uint64_t>(sourceBytes);
                                    const uint64_t estimatedBytes = job->sourceFileBytes * kEstimatedParseMultiplier;
                                    MEMORYSTATUSEX memory{};
                                    memory.dwLength = sizeof(memory);
                                    const bool haveMem = (GlobalMemoryStatusEx(&memory) != 0);
                                    const uint64_t availPhys = haveMem ? static_cast<uint64_t>(memory.ullAvailPhys) : 0ull;
                                    const uint64_t availTotal = haveMem ? static_cast<uint64_t>(memory.ullAvailPhys + memory.ullAvailPageFile) : 0ull;
                                    const bool tooLittlePhys = haveMem && (availPhys <= kSystemReserveBytes || estimatedBytes > (availPhys - kSystemReserveBytes));
                                    const bool tooLittleTotal = haveMem && (availTotal <= (kSystemReserveBytes * 2ull) || estimatedBytes > (availTotal - (kSystemReserveBytes * 2ull)));
                                    // Allow load when physical memory is tight but total commit headroom exists (dense F4 landscape).
                                    if (tooLittlePhys && tooLittleTotal)
                                    {
                                        char memBuf[256];
                                        std::snprintf(memBuf, sizeof(memBuf),
                                            "Proxy OBJ parse was deferred because estimated CPU memory would exceed the F4 budget (est=%lluMB availPhys=%lluMB availTotal=%lluMB).",
                                            static_cast<unsigned long long>(estimatedBytes / (1024ull * 1024ull)),
                                            static_cast<unsigned long long>(availPhys / (1024ull * 1024ull)),
                                            static_cast<unsigned long long>(availTotal / (1024ull * 1024ull)));
                                        job->error = memBuf;
                                    }
                                    else
                                    {
                                        job->success = ob::LoadWavefrontObj(meshPath, job->mesh,
                                            job->error, &job->cancelRequested);
                                        // Hierarchy prepare on the worker (CPU-only): cache
                                        // load or preprocess+build. Skipped when cancelled,
                                        // non-CLOD variant, or below the 10k-tri gate; the
                                        // render thread then uses the full upload fallback.
                                        if (job->success && job->buildClodHierarchy &&
                                            !job->cancelRequested.load(std::memory_order_acquire) &&
                                            job->mesh.indices.size() / 3 >= 10000)
                                        {
                                            const auto prepStart = std::chrono::steady_clock::now();
                                            std::error_code writeTimeEc;
                                            const auto writeTime = std::filesystem::last_write_time(meshPath, writeTimeEc);
                                            const uint64_t sourceWriteTime = writeTimeEc ? 0
                                                : static_cast<uint64_t>(writeTime.time_since_epoch().count());
                                            std::string prepError;
                                            const bool preparedOk = ob::Renderer::BuildPreparedImportedMeshCPU(
                                                meshPath, job->mesh.vertices, job->mesh.indices,
                                                true, true, job->sourceFileBytes, sourceWriteTime,
                                                job->prepared, prepError);
                                            job->prepareMs = std::chrono::duration<double, std::milli>(
                                                std::chrono::steady_clock::now() - prepStart).count();
                                            if (preparedOk)
                                            {
                                                job->hasPreparedMesh = true;
                                                job->mesh = ob::ImportedObjMesh{}; // payload supersedes raw mesh
                                            }
                                            else
                                            {
                                                job->prepareError = prepError; // render-thread fallback
                                            }
                                        }
                                    }
                                }
                            }
                            catch (const std::exception& e)
                            {
                                try { job->error = std::string("Proxy OBJ parse exception: ") + e.what(); }
                                catch (...) {}
                                job->success = false;
                            }
                            catch (...)
                            {
                                try { job->error = "Unknown proxy OBJ parse exception."; }
                                catch (...) {}
                                job->success = false;
                            }
                            job->elapsedMs = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - loadStart).count();
                            job->complete.store(true, std::memory_order_release);
                            g_benchmark4kMeshWorkerBusy.store(false, std::memory_order_release);
                        });
                    }
                    catch (...)
                    {
                        g_benchmark4kMeshWorkerBusy.store(false, std::memory_order_release);
                        g_bench4k.meshLoadJob.reset();
                        g_bench4k.loadingMeshPath.clear();
                        throw;
                    }
                    g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " parsing proxy mesh in background...";
                    Benchmark4KTrace("proxy-mesh-worker-start", meshPath.c_str());
                    renderBenchFrame(false);
                    return;
                }

                if (g_bench4k.loadingMeshPath != meshPath)
                {
                    Benchmark4KFail("Benchmark mesh-worker path did not match the active preload path.");
                    return;
                }
                auto job = g_bench4k.meshLoadJob;
                if (!job->complete.load(std::memory_order_acquire))
                {
                    g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " parsing proxy mesh...";
                    renderBenchFrame(false);
                    return;
                }

                g_bench4k.meshLoadJob.reset();
                g_bench4k.loadingMeshPath.clear();
                if (!job->success)
                {
                    Benchmark4KTrace("proxy-mesh-worker-failed", job->error.c_str());
                    Benchmark4KFail("Proxy mesh load failed: " + job->error);
                    return;
                }

                char parseDetail[256]{};
                std::snprintf(parseDetail, sizeof(parseDetail), "sourceBytes=%llu parseMs=%.2f prepareMs=%.2f prepared=%d cacheHit=%d",
                    static_cast<unsigned long long>(job->sourceFileBytes), job->elapsedMs, job->prepareMs,
                    job->hasPreparedMesh ? 1 : 0, (job->hasPreparedMesh && job->prepared.cacheHit) ? 1 : 0);
                Benchmark4KTrace("proxy-mesh-worker-complete", parseDetail);
                if (!job->prepareError.empty())
                    Benchmark4KTrace("proxy-prepare-fallback", job->prepareError.c_str());
                std::string meshErr;
                // Real CLOD: hierarchies are prepared on the mesh worker (cache load or
                // build) and uploaded here on the render thread; source buffers remain
                // the fallback. Without a prepared payload (small meshes, cancelled or
                // failed prepare, variant A/B), the full upload path prepares inline.
                const bool loaded = job->hasPreparedMesh
                    ? g_renderer.UploadPreparedImportedMesh(meshPath, std::move(job->prepared), meshErr)
                    : g_renderer.UploadImportedMeshAsset(meshPath, std::move(job->mesh), meshErr, BenchClodEnabled());
                if (!loaded)
                {
                    Benchmark4KTrace("proxy-source-upload-failed", meshErr.c_str());
                    Benchmark4KFail("Proxy mesh upload failed: " + meshErr);
                    return;
                }
                Benchmark4KTrace("proxy-source-upload-complete", meshPath.c_str());
            }
            else Benchmark4KTrace("mesh-already-resident", meshPath.c_str());
            g_bench4k.preloadMeshIndex++;
            renderBenchFrame(false); // keep UI responsive and allow texture streaming to progress
            return;
        }
        if (caseResult.estTriangles == 0)
        {
            for (const auto& object : g_bench4k.activeRenderObjects)
                caseResult.estTriangles += g_renderer.ImportedMeshSourceTriangleCount(object.meshAssetPath);
            if (caseResult.estTriangles == 0)
            {
                Benchmark4KFail("Persistent landscape source triangle count could not be verified after mesh preload");
                return;
            }
        }
        // Start warmup.
        g_bench4k.phase = Benchmark4KState::Phase::Warmup;
        g_bench4k.frameInPhase = 0;
        g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " warmup...";
        (void)caseResult;
        renderBenchFrame(false);
        return;
    }
    case Benchmark4KState::Phase::Warmup:
    case Benchmark4KState::Phase::Sampling:
    {
        if (g_bench4k.caseIndex < 0 || g_bench4k.caseIndex >= static_cast<int>(g_bench4k.cases.size()) || g_bench4k.results.empty())
        {
            Benchmark4KFail("Invalid benchmark case state during warmup/sampling");
            return;
        }
        const Benchmark4KCase& c = g_bench4k.cases[g_bench4k.caseIndex];
        Benchmark4KCaseResult& r = g_bench4k.results.back();

        const ob::RenderStats st = renderBenchFrame(g_bench4k.phase == Benchmark4KState::Phase::Sampling);

        if (g_bench4k.phase == Benchmark4KState::Phase::Warmup)
        {
            g_bench4k.frameInPhase++;
            g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " warmup " +
                std::to_string(g_bench4k.frameInPhase) + "/" + std::to_string(c.warmupFrames) +
                " | tex " + std::to_string(st.residentTextureCount) + "/" + std::to_string(st.textureCount);
            if (g_bench4k.frameInPhase >= c.warmupFrames)
            {
                g_bench4k.phase = Benchmark4KState::Phase::Sampling;
                g_bench4k.frameInPhase = 0;
                g_bench4k.cpuSamples.clear();
                g_bench4k.gpuSamples.clear();
                g_bench4k.gpuShadowSamples.clear();
                g_bench4k.gpuSceneSamples.clear();
                g_bench4k.gpuPostSamples.clear();
                g_bench4k.frameSamples.clear();
                g_bench4k.gpuValidity = {};
            }
            return;
        }

        // Sampling
        g_bench4k.cpuSamples.push_back((double)st.cpuFrameMs);
        // GPU timing is asynchronous (D3D11 timestamp/disjoint query ring, DO_NOT_FLUSH polling).
        // A completed sample may be a few frames old; accept recent valid samples.
        // CPU timing is NEVER substituted for GPU timing.
        const uint32_t kMaxGpuTimingAgeFrames = 8;
        ob::benchstats::ClassifyGpuTimingSample(
            st.gpuTimingAvailable, st.gpuTimingAgeFrames, st.gpuRenderTimeMs,
            kMaxGpuTimingAgeFrames, g_bench4k.gpuValidity);
        Benchmark4KFrameSample fs{};
        fs.frame = static_cast<uint32_t>(g_bench4k.frameInPhase);
        fs.cpuMs = (double)st.cpuFrameMs;
        fs.gpuTimingAvailable = st.gpuTimingAvailable;
        fs.gpuTimingAgeFrames = st.gpuTimingAgeFrames;
        fs.gpuRenderTimeMsRaw = st.gpuRenderTimeMs;
        fs.gpuShadowMs = st.gpuShadowTimeMs;
        fs.gpuSceneMs = st.gpuSceneTimeMs;
        fs.gpuPostMs = st.gpuPostTimeMs;
        fs.cpuWorldMs = st.cpuWorldMs;
        fs.cpuTerrainMs = st.cpuTerrainMs;
        fs.cpuVegetationMs = st.cpuVegetationMs;
        fs.cpuShadowMs = st.cpuShadowMs;
        fs.cpuHeightStreamingMs = st.cpuHeightStreamingMs;
        fs.cpuResidencyMs = st.cpuResidencyMs;
        fs.cpuSubmitMs = st.cpuSubmitMs;
        fs.drawCalls = st.drawCalls;
        fs.drawCallsIndirect = st.drawCallsIndirect;
        fs.triangles = st.triangles;
        fs.terrainChunks = st.terrainChunksDrawn;
        fs.importedInstancedDrawCalls = st.importedInstancedDrawCalls;
        fs.importedFallbackDrawCalls = st.importedFallbackDrawCalls;
        fs.importedBatches = st.importedBatches;
        fs.importedInstancesSubmitted = st.importedInstancesSubmitted;
        fs.importedInstancesVisible = st.importedInstancesVisible;
        fs.importedInstancesRendered = st.importedInstancesRendered;
        fs.importedInstancesFrustumCulled = st.importedInstancesFrustumCulled;
        fs.importedInstancesDistanceCulled = st.importedInstancesDistanceCulled;
        fs.importedInstancesCapacityCulled = st.importedCulledByCapacity;
        fs.importedFallbackObjects = st.importedFallbackObjects;
        fs.importedRenderedTriangles = st.importedRenderedTriangles;
        fs.worldInstancesInput = st.instances;
        fs.worldResidentInstances = st.gpuResidentInstances;
        fs.worldVisibleInstances = st.visibleInstances;
        fs.worldGpuCandidates = st.gpuCandidateInstances;
        fs.worldGpuCulled = st.gpuCulledInstances;
        fs.clodObjectsConsidered = st.clodObjectsConsidered;
        fs.clodObjectsRendered = st.clodObjectsRendered;
        fs.clodObjectsFallback = st.clodObjectsFallback;
        fs.clodVisibleClusters = st.clodVisibleClusters;
        fs.clodFrustumCulledClusters = st.clodFrustumCulledClusters;
        fs.clodSelectedLodLevels = st.clodSelectedLodLevels;
        fs.clodRenderedTriangles = st.clodRenderedTriangles;
        fs.clodTrianglesAvoided = st.clodTrianglesAvoided;
        fs.clodInstancedObjects = st.clodInstancedObjects;
        for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
        {
            fs.gpuShadowCascadeMs[cascadeIndex] = st.gpuShadowCascadeMs[cascadeIndex];
            fs.shadowCasters[cascadeIndex] = st.shadowCasters[cascadeIndex];
            fs.shadowDraws[cascadeIndex] = st.shadowDraws[cascadeIndex];
            fs.shadowCulledFrustum[cascadeIndex] = st.shadowCulledFrustum[cascadeIndex];
            fs.shadowCulledTiny[cascadeIndex] = st.shadowCulledTiny[cascadeIndex];
            fs.shadowTriangles[cascadeIndex] = st.shadowTriangles[cascadeIndex];
        }
        fs.shadowLodRootDraws = st.shadowLodRootDraws;
        fs.hlodRenderedCells = st.hlodRenderedCells;
        fs.hlodRenderedBatches = st.hlodRenderedBatches;
        fs.hlodRenderedDrawCalls = st.hlodRenderedDrawCalls;
        fs.hlodRenderedTriangles = st.hlodRenderedTriangles;
        fs.hlodFallbackMissing = st.hlodFallbackMissing;
        fs.hlodFallbackNotReady = st.hlodFallbackNotReady;
        fs.hlodReadyProxies = st.hlodReadyProxies;
        fs.hlodPendingBuilds = st.hlodPendingBuilds;
        fs.textureMemoryBytes = st.textureMemoryBytes;
        fs.texturePendingUploadBytes = st.texturePendingUploadBytes;
        fs.residentTextureCount = st.residentTextureCount;
        fs.pendingTextureLoads = st.pendingTextureLoads;
        fs.missingMaterialTextures = st.missingMaterialTextures;
        if (st.gpuTimingAvailable && st.gpuTimingAgeFrames <= kMaxGpuTimingAgeFrames && st.gpuRenderTimeMs > 0.0f && std::isfinite(st.gpuRenderTimeMs))
        {
            g_bench4k.gpuSamples.push_back((double)st.gpuRenderTimeMs);
            if (std::isfinite(st.gpuShadowTimeMs) && st.gpuShadowTimeMs >= 0.0f) g_bench4k.gpuShadowSamples.push_back((double)st.gpuShadowTimeMs);
            if (std::isfinite(st.gpuSceneTimeMs) && st.gpuSceneTimeMs >= 0.0f) g_bench4k.gpuSceneSamples.push_back((double)st.gpuSceneTimeMs);
            if (std::isfinite(st.gpuPostTimeMs) && st.gpuPostTimeMs >= 0.0f) g_bench4k.gpuPostSamples.push_back((double)st.gpuPostTimeMs);
            fs.gpuAccepted = true;
            fs.gpuMs = (double)st.gpuRenderTimeMs;
        }
        g_bench4k.frameSamples.push_back(fs);
        r.lastStats = st;
        g_bench4k.frameInPhase++;
        g_bench4k.statusLine = "Case " + std::string(1, c.scene) + " sampling " +
            std::to_string(g_bench4k.frameInPhase) + "/" + std::to_string(c.sampleFrames) +
            " | CPU " + std::to_string(st.cpuFrameMs).substr(0,5) + "ms"
            " | GPU " + (fs.gpuAccepted ? std::to_string(fs.gpuMs).substr(0,5) : std::string("n/a")) +
            (fs.gpuAccepted ? "ms" : "") +
            " | tex " + std::to_string(st.residentTextureCount) + "/" + std::to_string(st.textureCount) +
            " pend " + std::to_string(st.pendingTextureLoads);

        if (g_bench4k.frameInPhase >= c.sampleFrames)
        {
            r.ok = true;
            r.stats = SummarizeBenchmarkSamples(g_bench4k.cpuSamples, g_bench4k.gpuSamples,
                g_bench4k.gpuShadowSamples, g_bench4k.gpuSceneSamples, g_bench4k.gpuPostSamples,
                g_bench4k.gpuValidity, kMaxGpuTimingAgeFrames);
            r.frameSamples = g_bench4k.frameSamples;
            {
                const auto pm = ob::benchmem::SampleProcessMemory();
                r.processMemoryAvailable = pm.available;
                r.processMemoryWorkingSetBytes = pm.workingSetBytes;
                r.processMemoryPrivateBytes = pm.privateBytes;
                const auto dm = ob::benchmem::SampleDxgiAdapterLocalMemory();
                r.dxgiMemoryAvailable = dm.available;
                r.dxgiLocalBudgetBytes = dm.localBudgetBytes;
                r.dxgiLocalCurrentUsageBytes = dm.localCurrentUsageBytes;
                r.dxgiAdapterName = dm.name;
            }
            r.texResidentBytes = st.textureMemoryBytes;
            r.texBudgetBytes = st.textureMemoryBudgetBytes;
            r.texPeakBytes = st.texturePeakMemoryBytes;
            r.texUploadTotal = st.textureBytesUploadedTotal;
            r.texResidentCount = (uint32_t)st.residentTextureCount;
            r.texPendingLoads = (uint32_t)st.pendingTextureLoads;
            r.missingTextures = st.missingMaterialTextures;
            r.pbrMaterialsActive = st.pbrMaterialsActive;
            r.full4KResident = st.fullTexture4KResidentCount;
            r.partialMipResident = st.partialMipResidentCount;
            r.fallbackOnly = st.texturesFallbackOnly;
            r.resident4K = st.textureResident4KCount;
            r.resident2K = st.textureResident2KCount;
            r.resident1KOrLess = st.textureResident1KOrLessCount;
            r.mipUpgradesThisFrame = st.textureResidentMipUpgradesThisFrame;
            r.mipDowngradesThisFrame = st.textureResidentMipDowngradesThisFrame;
            r.mipUpgradesTotal = st.textureResidentMipUpgradesTotal;
            r.mipDowngradesTotal = st.textureResidentMipDowngradesTotal;
            r.mipDeferredBudget = st.textureMipUpgradesDeferredBudget;
            r.mipDeferredMemory = st.textureMipUpgradesDeferredMemory;
            r.upgradeQueueDepth = st.textureUpgradeQueueDepth;
            r.decodedCpuBytes = st.textureDecodedCpuBytes;
            r.decodedCpuBudgetBytes = st.textureDecodedCpuBudgetBytes;
            r.pendingUploadBytes = st.texturePendingUploadBytes;
            r.pendingUploadBudgetBytes = st.texturePendingUploadBudgetBytesConfig;
            r.visibleTextures = st.textureVisibleTexturesThisFrame;
            r.visibleMaterials = st.textureUniqueMaterialsVisibleThisFrame;
            r.visibleRequestedBytes = st.textureVisibleRequestedBytesThisFrame;
            r.visibleResidentBytes = st.textureVisibleResidentBytesThisFrame;
            r.unsupportedPbrTexturePathDraws = st.unsupportedPbrTexturePathDraws;
            r.fallbackMaterialBindings = st.fallbackMaterialBindings;
            r.texturesRequestedThisFrame = st.texturesRequestedThisFrame;
            r.texturesDecodedThisFrame = st.texturesDecodedThisFrame;
            r.texturesUploadedThisFrame = st.texturesUploadedThisFrame;
            r.textureEvictionsTotal = (uint32_t)(std::min<uint64_t>)(st.textureEvictionsTotal, 0xFFFFFFFFu);
            r.textureEvictionsThisFrame = st.textureEvictionsThisFrame;
            r.textureUploadsSkippedByBudget = st.textureUploadsSkippedByBudget;
            r.textureLoadsSkippedBySizeLimit = st.textureLoadsSkippedBySizeLimit;
            Benchmark4KTrace("case-sampling-complete");
            Benchmark4KWriteReports(g_bench4k); // incremental report after each case

            // Advance to next case.
            g_bench4k.caseIndex++;
            if (g_bench4k.caseIndex >= static_cast<int>(g_bench4k.cases.size()))
            {
                Benchmark4KFinish("Completed (all cases)");
                return;
            }
            std::string cerr;
            if (!Benchmark4KBuildCase(g_bench4k.caseIndex, cerr)) { Benchmark4KFail(cerr); return; }
            g_bench4k.phase = Benchmark4KState::Phase::PreloadingMeshes;
            g_bench4k.frameInPhase = 0;
            g_bench4k.preloadMeshIndex = 0;
        }
        return;
    }
    default:
        return;
    }
    }
    catch (const std::exception& e)
    {
        Benchmark4KFail(std::string("Exception: ") + (e.what() ? e.what() : "unknown"));
        return;
    }
    catch (...)
    {
        Benchmark4KFail("Unknown exception in benchmark tick");
        return;
    }
}

static bool Benchmark4KActive()
{
    switch (g_bench4k.phase)
    {
    case Benchmark4KState::Phase::LoadingManifest:
    case Benchmark4KState::Phase::PreloadingMeshes:
    case Benchmark4KState::Phase::Warmup:
    case Benchmark4KState::Phase::Sampling:
        return true;
    default:
        return false;
    }
}




static float PickDot(const ob::Vec3& a, const ob::Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static ob::Vec3 PickNormalize(const ob::Vec3& v)
{
    const float lenSq = PickDot(v, v);

    if (lenSq <= 0.000001f)
        return ob::Vec3(0.0f, 0.0f, 1.0f);

    return v * (1.0f / sqrtf(lenSq));
}

static bool PickRaySphere(
    const ob::Vec3& origin,
    const ob::Vec3& direction,
    const ob::Vec3& center,
    float radius,
    float& outDistance)
{
    const ob::Vec3 offset = origin - center;

    const float b = PickDot(offset, direction);
    const float c = PickDot(offset, offset) - radius * radius;
    const float discriminant = b * b - c;

    if (discriminant < 0.0f)
        return false;

    const float root = sqrtf(discriminant);
    float distance = -b - root;

    if (distance < 0.0f)
        distance = -b + root;

    if (distance < 0.0f)
        return false;

    outDistance = distance;
    return true;
}

// Editor picking and transform overlays use coordinates relative to the
// camera's region origin. This matches FlyCam::pos and avoids interpreting an
// object's local offset as if it belonged to the camera's region.
static bool TryGetScenePositionInEditorFrame(
    const ob::SceneDocument& doc,
    ob::ObjID id,
    ob::Vec3& framePosition)
{
    if (!g_cam.hasWorldPosition)
    {
        framePosition = ob::GetWorldPosition(doc, id);
        return std::isfinite(framePosition.x) && std::isfinite(framePosition.y) &&
            std::isfinite(framePosition.z);
    }

    ob::WorldPosition objectPosition;
    ob::WorldPosition regionOrigin;
    ob::Vec3d relative;
    if (!ob::TryGetWorldPosition(doc, id, objectPosition) ||
        !regionOrigin.SetRegionOffset(g_cam.worldPosition.regionX,
            g_cam.worldPosition.regionY, g_cam.worldPosition.regionZ, ob::Vec3d()) ||
        !objectPosition.TryDeltaFrom(regionOrigin, relative))
        return false;

    const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
    if (std::abs(relative.x) > maxFloat || std::abs(relative.y) > maxFloat ||
        std::abs(relative.z) > maxFloat)
        return false;

    framePosition = ob::Vec3(static_cast<float>(relative.x),
        static_cast<float>(relative.y), static_cast<float>(relative.z));
    return std::isfinite(framePosition.x) && std::isfinite(framePosition.y) &&
        std::isfinite(framePosition.z);
}

static void PickViewportObject(
    ImVec2 mouse,
    ImVec2 viewportMin,
    ImVec2 viewportMax)
{
    if (g_renderer.WorldEnabled())
        return;

    const float width = viewportMax.x - viewportMin.x;
    const float height = viewportMax.y - viewportMin.y;

    if (width <= 1.0f || height <= 1.0f)
        return;

    const ob::Ray ray = ob::MakeViewportRay(
        g_cam, mouse.x, mouse.y, viewportMin.x, viewportMin.y, width, height, 60.0f);

    ob::SceneDocument& doc = ActiveScene();
    float nearestDistance = FLT_MAX;
    ob::ObjID nearestId = 0;

    for (const auto& object : doc.objs)
    {
        if (!object.hasMesh || !ob::IsActiveInHierarchy(doc, object.id))
            continue;

        ob::Vec3 center;
        if (!TryGetScenePositionInEditorFrame(doc, object.id, center))
            continue;
        const ob::Vec3 wScale = ob::GetWorldScaleApprox(doc, object.id);
        const float maxScale = (std::max)(wScale.x, (std::max)(wScale.y, wScale.z));

        if (maxScale <= 0.0001f)
            continue;

        float baseRadius = 0.8660254f;
        if (object.meshIdx == ob::PRIM_CAPSULE) baseRadius = 1.12f;
        else if (object.meshIdx == ob::PRIM_PLANE) baseRadius = 1.42f;
        const float radius = baseRadius * maxScale;

        float distance = 0.0f;
        if (PickRaySphere(ray.origin, ray.direction, center, radius, distance))
        {
            if (distance < nearestDistance)
            {
                nearestDistance = distance;
                nearestId = object.id;
            }
        }
    }

    doc.selectedId = nearestId;
}

static ob::SceneObjectData* GetSelectedSceneObj()
{
    ob::SceneDocument& doc = ActiveScene();
    return ob::FindObj(doc, doc.selectedId);
}

static bool ProjectWorldToViewport(
    const ob::Vec3& worldPos,
    const ob::Mat4& viewProj,
    ImVec2 vpMin,
    ImVec2 vpMax,
    ImVec2& outScreen)
{
    const float cx =
        worldPos.x * viewProj.m[0][0] +
        worldPos.y * viewProj.m[1][0] +
        worldPos.z * viewProj.m[2][0] +
        viewProj.m[3][0];

    const float cy =
        worldPos.x * viewProj.m[0][1] +
        worldPos.y * viewProj.m[1][1] +
        worldPos.z * viewProj.m[2][1] +
        viewProj.m[3][1];

    const float cw =
        worldPos.x * viewProj.m[0][3] +
        worldPos.y * viewProj.m[1][3] +
        worldPos.z * viewProj.m[2][3] +
        viewProj.m[3][3];

    if (cw <= 0.001f)
        return false;

    const float ndcX = cx / cw;
    const float ndcY = cy / cw;

    const float width = vpMax.x - vpMin.x;
    const float height = vpMax.y - vpMin.y;

    outScreen.x = vpMin.x + (ndcX * 0.5f + 0.5f) * width;
    outScreen.y = vpMin.y + (0.5f - ndcY * 0.5f) * height;
    return true;
}

static float DistancePointToSegment2D(ImVec2 p, ImVec2 a, ImVec2 b)
{
    const float abx = b.x - a.x;
    const float aby = b.y - a.y;
    const float lenSq = abx * abx + aby * aby;

    if (lenSq <= 1e-5f)
    {
        const float dx = p.x - a.x;
        const float dy = p.y - a.y;
        return sqrtf(dx * dx + dy * dy);
    }

    const float t = ImClamp(((p.x - a.x) * abx + (p.y - a.y) * aby) / lenSq, 0.0f, 1.0f);
    const float cx = a.x + abx * t;
    const float cy = a.y + aby * t;
    const float dx = p.x - cx;
    const float dy = p.y - cy;
    return sqrtf(dx * dx + dy * dy);
}

static bool ClosestPointOnAxisToRay(
    const ob::Vec3& axisOrigin,
    const ob::Vec3& axisDir,
    const ob::Ray& ray,
    float& outAxisT)
{
    const ob::Vec3 w0 = axisOrigin - ray.origin;
    const float b = ob::Dot(axisDir, ray.direction);
    const float d = ob::Dot(axisDir, w0);
    const float e = ob::Dot(ray.direction, w0);
    const float denom = 1.0f - b * b;

    if (denom < 0.005f)
        return false;

    const float rayS = (e - b * d) / denom;
    if (rayS <= 0.0f)
        return false;

    outAxisT = (b * e - d) / denom;
    return true;
}

static bool RayPlaneRingAngle(
    const ob::Ray& ray,
    const ob::Vec3& center,
    const ob::Vec3& normal,
    const ob::Vec3& u,
    const ob::Vec3& v,
    float& outAngle)
{
    const float denom = ob::Dot(ray.direction, normal);
    if (fabsf(denom) < 0.15f)
        return false;

    const float t = ob::Dot(center - ray.origin, normal) / denom;
    if (t <= 0.0f)
        return false;

    const ob::Vec3 hit = ray.origin + ray.direction * t;
    const ob::Vec3 rel = hit - center;
    if (ob::Length(rel) < 1e-4f)
        return false;

    outAngle = atan2f(ob::Dot(rel, v), ob::Dot(rel, u));
    return true;
}

static void DrawGizmoBadge(
    ImDrawList* dl,
    ImVec2 mn,
    ImVec2 mx,
    ImVec2 mousePos,
    ImU32 borderCol,
    const char* text)
{
    const float bw = TW(R13, text) + 14.0f;
    const ImVec2 badgePos(
        ImClamp(mousePos.x + 14.0f, mn.x + 6.0f, mx.x - bw - 6.0f),
        ImClamp(mousePos.y - 26.0f, mn.y + 6.0f, mx.y - 26.0f));
    dl->AddRectFilled(badgePos, ImVec2(badgePos.x + bw, badgePos.y + 22.0f), IM_COL32(14, 16, 23, 225), 4.0f);
    dl->AddRect(badgePos, ImVec2(badgePos.x + bw, badgePos.y + 22.0f), borderCol, 4.0f);
    Txt(dl, R13, ImVec2(badgePos.x + 7.0f, badgePos.y + 11.0f), K::TextHi, text);
}

static bool UpdateAndDrawAxisGizmo(
    ImDrawList* dl,
    ImVec2 mn,
    ImVec2 mx,
    bool hovered,
    bool flying,
    ob::SceneDocument& doc,
    ob::SceneObjectData* selObj,
    const ob::Mat4& viewProj,
    bool isScale)
{
    const float vpW = mx.x - mn.x;
    const float vpH = mx.y - mn.y;

    ob::Vec3 axisDirs[3] = {
        ob::Vec3(1.0f, 0.0f, 0.0f),
        ob::Vec3(0.0f, 1.0f, 0.0f),
        ob::Vec3(0.0f, 0.0f, 1.0f)
    };
    if (isScale)
    {
        const ob::Mat4 rotMat = ob::GetWorldRotationMatrix(doc, selObj->id);
        for (int a = 0; a < 3; ++a)
            axisDirs[a] = ob::Normalize(ob::TransformDir(rotMat, axisDirs[a]));
    }

    const ImU32 axisCols[3] = {
        IM_COL32(235, 72, 72, 255),
        IM_COL32(82, 220, 96, 255),
        IM_COL32(76, 154, 255, 255)
    };
    const char* axisNames[3] = { "X", "Y", "Z" };
    const ImU32 highlightCol = IM_COL32(255, 215, 64, 255);

    ob::Vec3 objPos;
    if (!TryGetScenePositionInEditorFrame(doc, selObj->id, objPos))
        return g_gizmoActiveAxis >= 0;
    const float distToCam = ob::Length(objPos - g_cam.pos);
    const float gizmoLen = (std::max)(0.25f, distToCam * 0.14f);

    ImVec2 origin2D;
    if (!ProjectWorldToViewport(objPos, viewProj, mn, mx, origin2D))
        return g_gizmoActiveAxis >= 0;

    ImVec2 tip2D[3];
    bool axisVisible[3] = { false, false, false };
    float axisDepth[3] = { 0.0f, 0.0f, 0.0f };

    for (int a = 0; a < 3; ++a)
    {
        const ob::Vec3 endWorld = objPos + axisDirs[a] * gizmoLen;
        axisDepth[a] = ob::Length(endWorld - g_cam.pos);
        axisVisible[a] = ProjectWorldToViewport(endWorld, viewProj, mn, mx, tip2D[a]);
    }

    ImGuiIO& io = ImGui::GetIO();

    int hoveredAxis = -1;
    if (g_gizmoActiveAxis < 0 && hovered && !flying)
    {
        if (isScale)
        {
            const float cdx = io.MousePos.x - origin2D.x;
            const float cdy = io.MousePos.y - origin2D.y;
            if (sqrtf(cdx * cdx + cdy * cdy) <= 9.0f)
                hoveredAxis = 3;
        }

        if (hoveredAxis < 0)
        {
            float bestDist = 11.0f;
            for (int a = 0; a < 3; ++a)
            {
                if (!axisVisible[a])
                    continue;

                const float d = DistancePointToSegment2D(io.MousePos, origin2D, tip2D[a]);
                if (d < bestDist)
                {
                    bestDist = d;
                    hoveredAxis = a;
                }
            }
        }
    }

    bool consumedClick = false;
    if (hovered && !flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoveredAxis >= 0)
    {
        consumedClick = true;
        if (isScale && hoveredAxis == 3)
        {
            g_gizmoUndoSnap = ob::CaptureSnapshot(doc, "Scale GameObject");
            g_gizmoHasUndoSnap = true;
            g_gizmoDidModify = false;
            g_gizmoActiveAxis = 3;
            g_gizmoActiveObj = selObj->id;
            g_gizmoActiveTool = 2;
            g_gizmoDragStartVec = ob::Vec3(selObj->scl[0], selObj->scl[1], selObj->scl[2]);
            g_gizmoDragAccum = 0.0f;
        }
        else
        {
            const ob::Ray ray = ob::MakeViewportRay(
                g_cam, io.MousePos.x, io.MousePos.y, mn.x, mn.y, vpW, vpH, 60.0f);

            float startT = 0.0f;
            if (ClosestPointOnAxisToRay(objPos, axisDirs[hoveredAxis], ray, startT))
            {
                g_gizmoUndoSnap = ob::CaptureSnapshot(doc, isScale ? "Scale GameObject" : "Move GameObject");
                g_gizmoHasUndoSnap = true;
                g_gizmoDidModify = false;
                g_gizmoActiveAxis = hoveredAxis;
                g_gizmoActiveObj = selObj->id;
                g_gizmoActiveTool = isScale ? 2 : 0;
                g_gizmoDragStartVec = isScale
                    ? ob::Vec3(selObj->scl[0], selObj->scl[1], selObj->scl[2])
                    : ob::Vec3(selObj->pos[0], selObj->pos[1], selObj->pos[2]);
                g_gizmoHasStartWorldPosition =
                    !isScale && selObj->hasWorldPosition && selObj->parentId == 0;
                if (g_gizmoHasStartWorldPosition)
                    g_gizmoDragStartWorldPosition = selObj->worldPosition;
                g_gizmoDragOrigin = objPos;
                g_gizmoDragAxisDir = axisDirs[hoveredAxis];
                g_gizmoHasParent = (selObj->parentId != 0);
                if (g_gizmoHasParent)
                    g_gizmoInvParent = ob::InverseUpper3x3(ob::GetWorldMatrix(doc, selObj->parentId));
                g_gizmoDragStartT = startT;
                g_gizmoDragRefLen = gizmoLen;
            }
        }
    }

    float uniformFactor = 1.0f;
    if (g_gizmoActiveAxis >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !flying)
    {
        if (isScale && g_gizmoActiveAxis == 3)
        {
            g_gizmoDragAccum += (io.MouseDelta.x - io.MouseDelta.y) * 0.008f;
            uniformFactor = (std::max)(0.001f, 1.0f + g_gizmoDragAccum);
            selObj->scl[0] = ImClamp(g_gizmoDragStartVec.x * uniformFactor, 0.001f, 1000.0f);
            selObj->scl[1] = ImClamp(g_gizmoDragStartVec.y * uniformFactor, 0.001f, 1000.0f);
            selObj->scl[2] = ImClamp(g_gizmoDragStartVec.z * uniformFactor, 0.001f, 1000.0f);
            if (fabsf(io.MouseDelta.x) > 0.0f || fabsf(io.MouseDelta.y) > 0.0f)
                g_gizmoDidModify = true;
        }
        else
        {
            const ob::Ray ray = ob::MakeViewportRay(
                g_cam, io.MousePos.x, io.MousePos.y, mn.x, mn.y, vpW, vpH, 60.0f);

            float currentT = 0.0f;
            if (ClosestPointOnAxisToRay(
                g_gizmoDragOrigin, g_gizmoDragAxisDir, ray, currentT))
            {
                const float delta = currentT - g_gizmoDragStartT;
                if (fabsf(delta) > 1e-5f)
                    g_gizmoDidModify = true;

                if (isScale)
                {
                    const int a = g_gizmoActiveAxis;
                    const float startScl =
                        (a == 0) ? g_gizmoDragStartVec.x :
                        ((a == 1) ? g_gizmoDragStartVec.y : g_gizmoDragStartVec.z);
                    const float stepScale = (std::max)(0.5f, fabsf(startScl));
                    selObj->scl[a] = ImClamp(
                        startScl + (delta / (std::max)(0.25f, g_gizmoDragRefLen)) * stepScale,
                        0.001f, 1000.0f);
                }
                else
                {
                    const ob::Vec3 worldDelta = g_gizmoDragAxisDir * delta;
                    const ob::Vec3 localDelta = g_gizmoHasParent
                        ? ob::TransformDir(g_gizmoInvParent, worldDelta)
                        : worldDelta;
                    const ob::Vec3 newPos = g_gizmoDragStartVec + localDelta;
                    if (g_gizmoHasStartWorldPosition)
                    {
                        ob::WorldPosition adjusted = g_gizmoDragStartWorldPosition;
                        if (adjusted.AddOffset(ob::Vec3d(
                            static_cast<double>(newPos.x - g_gizmoDragStartVec.x),
                            static_cast<double>(newPos.y - g_gizmoDragStartVec.y),
                            static_cast<double>(newPos.z - g_gizmoDragStartVec.z))))
                        {
                            selObj->worldPosition = adjusted;
                            selObj->pos[0] = static_cast<float>(adjusted.local.x);
                            selObj->pos[1] = static_cast<float>(adjusted.local.y);
                            selObj->pos[2] = static_cast<float>(adjusted.local.z);
                        }
                    }
                    else
                    {
                        selObj->pos[0] = newPos.x;
                        selObj->pos[1] = newPos.y;
                        selObj->pos[2] = newPos.z;
                    }
                }
            }
        }

        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }
    else if (hoveredAxis >= 0)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    // Recompute projected points after any transform update so the gizmo tracks without 1-frame lag.
    ob::Vec3 drawPos;
    if (TryGetScenePositionInEditorFrame(doc, selObj->id, drawPos) &&
        ProjectWorldToViewport(drawPos, viewProj, mn, mx, origin2D))
    {
        const float baseLen = (std::max)(0.25f, ob::Length(drawPos - g_cam.pos) * 0.14f);
        for (int a = 0; a < 3; ++a)
        {
            float lenScale = 1.0f;
            if (isScale && g_gizmoActiveAxis == a)
            {
                const float startScl =
                    (a == 0) ? g_gizmoDragStartVec.x :
                    ((a == 1) ? g_gizmoDragStartVec.y : g_gizmoDragStartVec.z);
                lenScale = ImClamp(selObj->scl[a] / (std::max)(0.001f, startScl), 0.35f, 2.2f);
            }
            else if (isScale && g_gizmoActiveAxis == 3)
            {
                lenScale = ImClamp(1.0f + g_gizmoDragAccum, 0.35f, 2.2f);
            }

            const ob::Vec3 endWorld = drawPos + axisDirs[a] * (baseLen * lenScale);
            axisDepth[a] = ob::Length(endWorld - g_cam.pos);
            axisVisible[a] = ProjectWorldToViewport(endWorld, viewProj, mn, mx, tip2D[a]);
        }

        int order[3] = { 0, 1, 2 };
        std::sort(order, order + 3, [&](int a, int b)
            {
                const bool aHi = (a == g_gizmoActiveAxis || a == hoveredAxis);
                const bool bHi = (b == g_gizmoActiveAxis || b == hoveredAxis);
                if (aHi != bHi) return !aHi;
                return axisDepth[a] > axisDepth[b];
            });

        dl->PushClipRect(mn, mx, true);

        for (int idx = 0; idx < 3; ++idx)
        {
            const int a = order[idx];
            if (!axisVisible[a])
                continue;

            const bool hi = (a == g_gizmoActiveAxis || a == hoveredAxis || (isScale && (g_gizmoActiveAxis == 3 || hoveredAxis == 3)));
            const ImU32 col = hi ? highlightCol : axisCols[a];
            const float thickness = hi ? 4.0f : 2.8f;

            const float dx = tip2D[a].x - origin2D.x;
            const float dy = tip2D[a].y - origin2D.y;
            const float len2D = sqrtf(dx * dx + dy * dy);
            if (len2D < 2.0f)
                continue;

            const ImVec2 dir2D(dx / len2D, dy / len2D);
            const ImVec2 perp2D(-dir2D.y, dir2D.x);
            const ImVec2 shaftEnd(tip2D[a].x - dir2D.x * 6.0f, tip2D[a].y - dir2D.y * 6.0f);

            dl->AddLine(origin2D, shaftEnd, IM_COL32(10, 12, 18, 190), thickness + 2.0f);
            dl->AddLine(origin2D, shaftEnd, col, thickness);

            if (isScale)
            {
                const float halfBox = hi ? 5.5f : 4.5f;
                const ImVec2 bMin(tip2D[a].x - halfBox, tip2D[a].y - halfBox);
                const ImVec2 bMax(tip2D[a].x + halfBox, tip2D[a].y + halfBox);
                dl->AddRectFilled(ImVec2(bMin.x - 1.0f, bMin.y - 1.0f), ImVec2(bMax.x + 1.0f, bMax.y + 1.0f), IM_COL32(10, 12, 18, 220), 1.5f);
                dl->AddRectFilled(bMin, bMax, col, 1.5f);

                const ImVec2 labelCenter(tip2D[a].x + dir2D.x * 14.0f, tip2D[a].y + dir2D.y * 14.0f);
                const float lw = TW(SB125, axisNames[a]);
                Txt(dl, SB125, ImVec2(labelCenter.x - lw * 0.5f, labelCenter.y), col, axisNames[a]);
            }
            else
            {
                const ImVec2 arrowTip(tip2D[a].x + dir2D.x * 5.0f, tip2D[a].y + dir2D.y * 5.0f);
                const ImVec2 arrowBase(tip2D[a].x - dir2D.x * 9.0f, tip2D[a].y - dir2D.y * 9.0f);
                const float arrowHalfW = hi ? 6.0f : 5.0f;
                const ImVec2 wing1(arrowBase.x + perp2D.x * arrowHalfW, arrowBase.y + perp2D.y * arrowHalfW);
                const ImVec2 wing2(arrowBase.x - perp2D.x * arrowHalfW, arrowBase.y - perp2D.y * arrowHalfW);

                dl->AddTriangleFilled(arrowTip, wing1, wing2, col);

                const ImVec2 labelCenter(arrowTip.x + dir2D.x * 11.0f, arrowTip.y + dir2D.y * 11.0f);
                const float lw = TW(SB125, axisNames[a]);
                Txt(dl, SB125, ImVec2(labelCenter.x - lw * 0.5f, labelCenter.y), col, axisNames[a]);
            }
        }

        if (isScale)
        {
            const bool centerHi = (g_gizmoActiveAxis == 3 || hoveredAxis == 3);
            const float halfC = centerHi ? 6.0f : 5.0f;
            dl->AddRectFilled(
                ImVec2(origin2D.x - halfC - 1.5f, origin2D.y - halfC - 1.5f),
                ImVec2(origin2D.x + halfC + 1.5f, origin2D.y + halfC + 1.5f),
                IM_COL32(12, 14, 20, 230), 2.0f);
            dl->AddRectFilled(
                ImVec2(origin2D.x - halfC, origin2D.y - halfC),
                ImVec2(origin2D.x + halfC, origin2D.y + halfC),
                centerHi ? highlightCol : IM_COL32(220, 226, 240, 255), 2.0f);
        }
        else
        {
            dl->AddCircleFilled(origin2D, 5.5f, IM_COL32(12, 14, 20, 220), 16);
            dl->AddCircleFilled(origin2D, 4.0f, IM_COL32(240, 242, 248, 255), 16);
        }

        if (g_gizmoActiveAxis >= 0)
        {
            char valBuf[32];
            if (isScale && g_gizmoActiveAxis == 3)
            {
                snprintf(valBuf, sizeof(valBuf), "Scale: %.2fx", uniformFactor);
            }
            else if (isScale)
            {
                snprintf(valBuf, sizeof(valBuf), "%s: %.2f",
                    axisNames[g_gizmoActiveAxis], selObj->scl[g_gizmoActiveAxis]);
            }
            else
            {
                const float axisVal =
                    (g_gizmoActiveAxis == 0) ? drawPos.x :
                    ((g_gizmoActiveAxis == 1) ? drawPos.y : drawPos.z);
                snprintf(valBuf, sizeof(valBuf), "%s: %.2f",
                    axisNames[g_gizmoActiveAxis], axisVal);
            }
            DrawGizmoBadge(dl, mn, mx, io.MousePos, highlightCol, valBuf);
        }

        dl->PopClipRect();
    }

    return consumedClick || (g_gizmoActiveAxis >= 0);
}

static bool UpdateAndDrawRotateGizmo(
    ImDrawList* dl,
    ImVec2 mn,
    ImVec2 mx,
    bool hovered,
    bool flying,
    ob::SceneDocument& doc,
    ob::SceneObjectData* selObj,
    const ob::Mat4& viewProj)
{
    const float vpW = mx.x - mn.x;
    const float vpH = mx.y - mn.y;

    const ob::Vec3 axisDirs[3] = {
        ob::Vec3(1.0f, 0.0f, 0.0f),
        ob::Vec3(0.0f, 1.0f, 0.0f),
        ob::Vec3(0.0f, 0.0f, 1.0f)
    };
    const ob::Vec3 ringU[3] = {
        ob::Vec3(0.0f, 1.0f, 0.0f),
        ob::Vec3(0.0f, 0.0f, 1.0f),
        ob::Vec3(1.0f, 0.0f, 0.0f)
    };
    const ob::Vec3 ringV[3] = {
        ob::Vec3(0.0f, 0.0f, 1.0f),
        ob::Vec3(1.0f, 0.0f, 0.0f),
        ob::Vec3(0.0f, 1.0f, 0.0f)
    };
    const ImU32 axisCols[3] = {
        IM_COL32(235, 72, 72, 255),
        IM_COL32(82, 220, 96, 255),
        IM_COL32(76, 154, 255, 255)
    };
    const char* axisNames[3] = { "X", "Y", "Z" };
    const ImU32 highlightCol = IM_COL32(255, 215, 64, 255);

    ob::Vec3 objPos;
    if (!TryGetScenePositionInEditorFrame(doc, selObj->id, objPos))
        return g_gizmoActiveAxis >= 0;
    const float distToCam = ob::Length(objPos - g_cam.pos);
    const float radius = (std::max)(0.25f, distToCam * 0.14f);
    const ob::Vec3 toCam = ob::Normalize(g_cam.pos - objPos);

    ImVec2 origin2D;
    if (!ProjectWorldToViewport(objPos, viewProj, mn, mx, origin2D))
        return g_gizmoActiveAxis >= 0;

    constexpr int kSegs = 48;
    constexpr float kTwoPi = 6.28318530718f;

    ImVec2 ringPts[3][kSegs + 1];
    bool segVis[3][kSegs] = {};
    bool segFront[3][kSegs] = {};
    ImVec2 bestTangents[3] = {};
    float ringMinDist[3] = { FLT_MAX, FLT_MAX, FLT_MAX };

    ImGuiIO& io = ImGui::GetIO();

    for (int a = 0; a < 3; ++a)
    {
        ImVec2 pts[kSegs + 1];
        bool ptOk[kSegs + 1];
        ob::Vec3 worldPts[kSegs + 1];

        for (int s = 0; s <= kSegs; ++s)
        {
            const float ang = kTwoPi * (float)s / (float)kSegs;
            const ob::Vec3 offset = (ringU[a] * cosf(ang) + ringV[a] * sinf(ang)) * radius;
            worldPts[s] = objPos + offset;
            ptOk[s] = ProjectWorldToViewport(worldPts[s], viewProj, mn, mx, pts[s]);
            ringPts[a][s] = pts[s];
        }

        for (int s = 0; s < kSegs; ++s)
        {
            if (!ptOk[s] || !ptOk[s + 1])
                continue;

            segVis[a][s] = true;
            const ob::Vec3 midOffset = (worldPts[s] + worldPts[s + 1]) * 0.5f - objPos;
            const bool isFront = ob::Dot(midOffset, toCam) >= -0.05f * radius;
            segFront[a][s] = isFront;

            if (g_gizmoActiveAxis < 0 && hovered && !flying)
            {
                const float d = DistancePointToSegment2D(io.MousePos, pts[s], pts[s + 1]);
                const float weighted = isFront ? d : (d + 4.0f);
                if (weighted < ringMinDist[a])
                {
                    ringMinDist[a] = weighted;
                    const float tdx = pts[s + 1].x - pts[s].x;
                    const float tdy = pts[s + 1].y - pts[s].y;
                    const float tlen = sqrtf(tdx * tdx + tdy * tdy);
                    if (tlen > 1e-4f)
                        bestTangents[a] = ImVec2(tdx / tlen, tdy / tlen);
                }
            }
        }
    }

    int hoveredAxis = -1;
    if (g_gizmoActiveAxis < 0 && hovered && !flying)
    {
        float bestDist = 11.0f;
        for (int a = 0; a < 3; ++a)
        {
            if (ringMinDist[a] < bestDist)
            {
                bestDist = ringMinDist[a];
                hoveredAxis = a;
            }
        }
    }

    bool consumedClick = false;
    if (hovered && !flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoveredAxis >= 0)
    {
        consumedClick = true;
        const ob::Ray ray = ob::MakeViewportRay(
            g_cam, io.MousePos.x, io.MousePos.y, mn.x, mn.y, vpW, vpH, 60.0f);

        g_gizmoUndoSnap = ob::CaptureSnapshot(doc, "Rotate GameObject");
        g_gizmoHasUndoSnap = true;
        g_gizmoDidModify = false;
        g_gizmoActiveAxis = hoveredAxis;
        g_gizmoActiveObj = selObj->id;
        g_gizmoActiveTool = 1;
        g_gizmoDragStartVec = ob::Vec3(selObj->rot[0], selObj->rot[1], selObj->rot[2]);
        g_gizmoDragAccum = 0.0f;

        float startAngle = 0.0f;
        if (RayPlaneRingAngle(ray, objPos, axisDirs[hoveredAxis], ringU[hoveredAxis], ringV[hoveredAxis], startAngle))
        {
            g_gizmoRotUsePlane = true;
            g_gizmoRotPrevAngle = startAngle;
        }
        else
        {
            g_gizmoRotUsePlane = false;
            g_gizmoRotScreenDir = bestTangents[hoveredAxis];
        }
    }

    if (g_gizmoActiveAxis >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !flying)
    {
        const int a = g_gizmoActiveAxis;
        if (g_gizmoRotUsePlane)
        {
            const ob::Ray ray = ob::MakeViewportRay(
                g_cam, io.MousePos.x, io.MousePos.y, mn.x, mn.y, vpW, vpH, 60.0f);

            float currentAngle = 0.0f;
            if (RayPlaneRingAngle(ray, objPos, axisDirs[a], ringU[a], ringV[a], currentAngle))
            {
                float dAngle = currentAngle - g_gizmoRotPrevAngle;
                while (dAngle > ob::kPi) dAngle -= kTwoPi;
                while (dAngle < -ob::kPi) dAngle += kTwoPi;
                if (fabsf(dAngle) > 1e-5f)
                    g_gizmoDidModify = true;
                g_gizmoDragAccum += dAngle;
                g_gizmoRotPrevAngle = currentAngle;
            }
        }
        else
        {
            const float pxDelta =
                io.MouseDelta.x * g_gizmoRotScreenDir.x +
                io.MouseDelta.y * g_gizmoRotScreenDir.y;
            if (fabsf(pxDelta) > 0.0f)
                g_gizmoDidModify = true;
            g_gizmoDragAccum += pxDelta * (0.45f * ob::kDeg2Rad);
        }

        const float startVal =
            (a == 0) ? g_gizmoDragStartVec.x :
            ((a == 1) ? g_gizmoDragStartVec.y : g_gizmoDragStartVec.z);
        selObj->rot[a] = startVal + g_gizmoDragAccum * (180.0f / ob::kPi);

        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    else if (hoveredAxis >= 0)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    dl->PushClipRect(mn, mx, true);

    for (int pass = 0; pass < 2; ++pass)
    {
        for (int a = 0; a < 3; ++a)
        {
            const bool hi = (a == g_gizmoActiveAxis || a == hoveredAxis);
            if ((pass == 0 && hi) || (pass == 1 && !hi))
                continue;

            const ImU32 baseCol = hi ? highlightCol : axisCols[a];
            const ImU32 backCol = (baseCol & 0x00FFFFFFu) | (70u << 24);
            const float frontTh = hi ? 3.5f : 2.4f;
            const float backTh = hi ? 2.0f : 1.4f;

            for (int s = 0; s < kSegs; ++s)
            {
                if (!segVis[a][s])
                    continue;

                const bool front = segFront[a][s] || (g_gizmoActiveAxis == a);
                dl->AddLine(
                    ringPts[a][s],
                    ringPts[a][s + 1],
                    front ? baseCol : backCol,
                    front ? frontTh : backTh);
            }

            int bestLabelSeg = -1;
            float bestScreenRadius = -1.0f;
            for (int s = 0; s < kSegs; ++s)
            {
                if (!segVis[a][s] || !segFront[a][s])
                    continue;
                const float dx = ringPts[a][s].x - origin2D.x;
                const float dy = ringPts[a][s].y - origin2D.y;
                const float r2 = dx * dx + dy * dy;
                if (r2 > bestScreenRadius)
                {
                    bestScreenRadius = r2;
                    bestLabelSeg = s;
                }
            }
            if (bestLabelSeg >= 0 && bestScreenRadius > 9.0f)
            {
                const float dx = ringPts[a][bestLabelSeg].x - origin2D.x;
                const float dy = ringPts[a][bestLabelSeg].y - origin2D.y;
                const float r = sqrtf(dx * dx + dy * dy);
                const ImVec2 labelCenter(
                    ringPts[a][bestLabelSeg].x + (dx / r) * 11.0f,
                    ringPts[a][bestLabelSeg].y + (dy / r) * 11.0f);
                const float lw = TW(SB125, axisNames[a]);
                Txt(dl, SB125, ImVec2(labelCenter.x - lw * 0.5f, labelCenter.y), baseCol, axisNames[a]);
            }
        }
    }

    dl->AddCircleFilled(origin2D, 4.5f, IM_COL32(12, 14, 20, 220), 16);
    dl->AddCircleFilled(origin2D, 3.0f, IM_COL32(240, 242, 248, 255), 16);

    if (g_gizmoActiveAxis >= 0)
    {
        char valBuf[32];
        snprintf(valBuf, sizeof(valBuf), "%s: %.1f deg",
            axisNames[g_gizmoActiveAxis], selObj->rot[g_gizmoActiveAxis]);
        DrawGizmoBadge(dl, mn, mx, io.MousePos, highlightCol, valBuf);
    }

    dl->PopClipRect();

    return consumedClick || (g_gizmoActiveAxis >= 0);
}

static bool UpdateAndDrawTransformGizmo(
    ImDrawList* dl,
    ImVec2 mn,
    ImVec2 mx,
    bool hovered,
    bool flying)
{
    ob::SceneDocument& doc = ActiveScene();
    ob::SceneObjectData* selObj = GetSelectedSceneObj();
    if (g_gameView || g_renderer.WorldEnabled() || !selObj)
    {
        ResetGizmoDrag();
        return false;
    }

    const float vpW = mx.x - mn.x;
    const float vpH = mx.y - mn.y;
    if (vpW <= 1.0f || vpH <= 1.0f)
    {
        ResetGizmoDrag();
        return false;
    }

    if (g_gizmoActiveAxis >= 0 &&
        (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            flying ||
            g_gizmoActiveObj != selObj->id ||
            g_gizmoActiveTool != g_transformTool))
    {
        ResetGizmoDrag();
    }

    const ob::View view = g_cam.ToView(60.0f, 0.1f, 6000.0f);
    const float aspect = vpW / vpH;
    const ob::Mat4 viewProj = ob::Mul(view.ViewMatrix(), view.Proj(aspect));

    if (g_transformTool == 0)
        return UpdateAndDrawAxisGizmo(dl, mn, mx, hovered, flying, doc, selObj, viewProj, false);

    if (g_transformTool == 1)
        return UpdateAndDrawRotateGizmo(dl, mn, mx, hovered, flying, doc, selObj, viewProj);

    if (g_transformTool == 2)
        return UpdateAndDrawAxisGizmo(dl, mn, mx, hovered, flying, doc, selObj, viewProj, true);

    return false;
}

static void DrawViewportContent(ImDrawList* dl, ImVec2 mn, ImVec2 mx)



{
    g_vpRender = (g_viewTab == 0 || g_viewTab == 1);
    g_gameView = (g_viewTab == 1);
    if (g_vpRender)                           // always report the size, so the texture can be created before it is shown
    {
        g_vpW = (int)(mx.x - mn.x);
        g_vpH = (int)(mx.y - mn.y);
    }
    ID3D11ShaderResourceView* srv = g_renderer.ViewportSRV();

    if (!g_vpRender || !g_renderer.Ready() || !srv)
    {
        // placeholder (Asset Browser tab, or the renderer could not start)
        dl->AddRectFilledMultiColor(mn, mx, IM_COL32(17, 20, 30, 255), IM_COL32(17, 20, 30, 255), IM_COL32(8, 10, 15, 255), IM_COL32(8, 10, 15, 255));
        const char* t = g_renderer.Ready() ? "Viewport render target" : "Renderer unavailable - see Visual Studio output";
        const ImVec2 c((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
        Txt(dl, R14, ImVec2(c.x - TW(R14, t) * 0.5f, c.y), IM_COL32(70, 76, 98, 255), t);
        return;
    }

    dl->AddImage((ImTextureID)srv, mn, mx);

    // 4K benchmark HUD overlay (F4). Kept lightweight and text-only.
    if (Benchmark4KNotificationVisible())
    {
        char l1[256], l2[320], l3[320], l4[192];
        const char* phase = "Idle";
        switch (g_bench4k.phase) {
        case Benchmark4KState::Phase::LoadingManifest: phase = "LoadingManifest"; break;
        case Benchmark4KState::Phase::PreloadingMeshes: phase = "PreloadingMeshes"; break;
        case Benchmark4KState::Phase::Warmup: phase = "Warmup"; break;
        case Benchmark4KState::Phase::Sampling: phase = "Sampling"; break;
        case Benchmark4KState::Phase::Completed: phase = "Completed"; break;
        case Benchmark4KState::Phase::Cancelled: phase = "Cancelled"; break;
        case Benchmark4KState::Phase::Failed: phase = "Failed"; break;
        default: break;
        }
        const int done = (int)g_bench4k.results.size();
        const int total = (int)g_bench4k.cases.size();
        snprintf(l1, sizeof(l1), "F4 4K Asset Benchmark: %s  case %d/%d", phase, done, total);
        snprintf(l2, sizeof(l2), "%s", g_bench4k.statusLine.empty() ? "-" : g_bench4k.statusLine.c_str());
        snprintf(l3, sizeof(l3), "Report: %s", g_bench4k.reportPathTxt.empty() ? "(pending)" : g_bench4k.reportPathTxt.c_str());
        snprintf(l4, sizeof(l4), "RMB look | WASD move | E/Q rise/descend | wheel speed | Shift 4x");
        const float w = (std::max)({ TW(R13,l1), TW(R13,l2), TW(R13,l3), TW(R13,l4) }) + 20.0f;
        const float y0 = (g_showStats ? mn.y + 450.0f : mn.y + 10.0f);
        dl->AddRectFilled(ImVec2(mn.x + 10, y0), ImVec2(mn.x + 10 + w, y0 + 80), IM_COL32(10, 10, 16, 185), 4.0f);
        Txt(dl, R13, ImVec2(mn.x + 20, y0 + 8), K::TextHi, l1);
        Txt(dl, R13, ImVec2(mn.x + 20, y0 + 26), K::TextHi, l2);
        Txt(dl, R13, ImVec2(mn.x + 20, y0 + 44), K::TextHi, l3);
        Txt(dl, R13, ImVec2(mn.x + 20, y0 + 62), K::TextHi, l4);
    }

    // ---- camera control: an invisible button over the picture captures the mouse ----
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetCursorScreenPos(mn);
    ImGui::InvisibleButton("##vpinput", ImVec2(mx.x - mn.x, mx.y - mn.y), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();

    const bool flying =
        ImGui::IsItemActive() &&
        ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        !g_gameView;

    const bool gizmoBusy = UpdateAndDrawTransformGizmo(dl, mn, mx, hovered, flying);

    // Left-click selects the nearest object in Scene View.
    if (hovered &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !g_gameView &&
        !flying &&
        !gizmoBusy)
    {
        PickViewportObject(io.MousePos, mn, mx);
    }
    if ((hovered || flying) && !g_gameView && io.MouseWheel != 0.0f)
        g_cam.speed = ImClamp(g_cam.speed * std::pow(1.15f, io.MouseWheel), 0.5f, 600.0f);
    if (flying)
    {
        g_cam.yaw += io.MouseDelta.x * 0.0025f;
        g_cam.pitch = ImClamp(g_cam.pitch - io.MouseDelta.y * 0.0025f, -1.55f, 1.55f);
        const ob::Vec3 f = g_cam.Forward(), r = g_cam.Right();
        ob::Vec3 d(0, 0, 0);
        if (ImGui::IsKeyDown(ImGuiKey_W)) d = d + f;
        if (ImGui::IsKeyDown(ImGuiKey_S)) d = d - f;
        if (ImGui::IsKeyDown(ImGuiKey_D)) d = d + r;
        if (ImGui::IsKeyDown(ImGuiKey_A)) d = d - r;
        if (ImGui::IsKeyDown(ImGuiKey_E)) d = d + ob::Vec3(0, 1, 0);
        if (ImGui::IsKeyDown(ImGuiKey_Q)) d = d - ob::Vec3(0, 1, 0);
        const float boost = io.KeyShift ? 4.0f : 1.0f;
        const ob::Vec3 movement = d * (g_cam.speed * boost * io.DeltaTime);
        g_cam.Translate(ob::Vec3d(movement.x, movement.y, movement.z));
    }
    // A benchmark landscape is a free-fly inspection space. Do not clamp the
    // live camera to terrain while F4 is active or after its persistent scene
    // has been built; that clamp can otherwise move the camera without input.
    if (!Benchmark4KActive() && !g_bench4k.landscapeVisible)
        KeepCameraAboveGround(g_cam);

    // ---- optional statistics overlay (F3) ----
    if (g_showStats)
    {
        const ob::RenderStats& st = g_renderer.Stats();
        char l1[96], l2[128], l3[96], l4[128], l5[224], l6[192], l7[144], l8[160], l9[192], l10[160], l11[160], l12[192], l13[192], l14[192], l15[192], l16[192], l18[256];
        char l20[360], l20b[360], l20c[420], l21[420];
        snprintf(l1, sizeof(l1), "Mode: %s   Resolution: %d x %d", st.worldMode ? "open world" : "scene", g_renderer.Width(), g_renderer.Height());
        snprintf(l2, sizeof(l2), "Draw calls: %d   Terrain chunks: %u   Input instances: %llu   Triangles: %.2f M", st.drawCalls, st.terrainChunksDrawn, (unsigned long long)st.instances, (double)st.triangles / 1.0e6);
        snprintf(l3, sizeof(l3), "Cells visible: %d / %d   Camera speed: %.1f m/s", st.cellsVisible, st.cellsTotal, g_cam.speed);
        snprintf(l4, sizeof(l4), "GPU async: Candidates %u   Culled %u   Visible %u   Age %u frames", st.gpuCandidateInstances, st.gpuCulledInstances, st.visibleInstances, st.gpuStatsAgeFrames);
        snprintf(l5, sizeof(l5), "Targets %.0f MiB | Tex %d/%d resident (%d pend) | GPUtex(est) %.1f/%.1f MiB peak %.1f MiB | evict %llu (low-res fallback kept when possible)",
            (double)st.renderTargetMemoryBytes / (1024.0 * 1024.0),
            st.residentTextureCount, st.textureCount, st.pendingTextureLoads,
            (double)st.textureMemoryBytes / (1024.0 * 1024.0),
            (double)st.textureMemoryBudgetBytes / (1024.0 * 1024.0),
            (double)st.texturePeakMemoryBytes / (1024.0 * 1024.0),
            (unsigned long long)st.textureEvictionsTotal);
        if (st.gpuTimingAvailable)
            snprintf(l6, sizeof(l6), "GPU %.2f ms | Shadow %.2f | Scene %.2f | Post %.2f | CPU frame %.2f ms",
                st.gpuRenderTimeMs, st.gpuShadowTimeMs, st.gpuSceneTimeMs,
                st.gpuPostTimeMs, st.cpuFrameMs);
        else
            snprintf(l6, sizeof(l6), "GPU pass timing: measuring... | CPU frame %.2f ms", st.cpuFrameMs);
        snprintf(l7, sizeof(l7), "GPU culling: %.1f MiB allocated | %llu resident instances",
            (double)st.gpuCullingBufferBytes / (1024.0 * 1024.0),
            (unsigned long long)st.gpuResidentInstances);
        snprintf(l8, sizeof(l8), "World instance CPU: %.1f / %.1f MiB | Backing: %.1f MiB",
            (double)st.cpuWorldResidentBytes / (1024.0 * 1024.0),
            (double)st.cpuWorldResidentBudgetBytes / (1024.0 * 1024.0),
            (double)st.worldBackingStoreBytes / (1024.0 * 1024.0));
        snprintf(l9, sizeof(l9), "World cells: %u resident | %u loading | %llu loaded / %llu evicted",
            st.residentWorldCells, st.pendingWorldCellLoads,
            (unsigned long long)st.worldCellLoads, (unsigned long long)st.worldCellEvictions);
        snprintf(l10, sizeof(l10), "Height CPU: %.2f MiB | Backing: %.2f MiB | Pending tiles: %u",
            (double)st.heightFieldCpuResidentBytes / (1024.0 * 1024.0),
            (double)st.heightFieldBackingStoreBytes / (1024.0 * 1024.0), st.pendingHeightTileLoads);
        snprintf(l11, sizeof(l11), "Height GPU: %u/8 tiles (%u/%u visible) | %.2f/%.2f MiB | %llu uploads, %llu evictions",
            st.residentHeightGpuTiles,
            st.residentVisibleHeightTiles, st.requestedVisibleHeightTiles,
            (double)st.heightGpuMemoryBytes / (1024.0 * 1024.0),
            (double)st.heightGpuMemoryBudgetBytes / (1024.0 * 1024.0),
            (unsigned long long)st.heightGpuTileUploads,
            (unsigned long long)st.heightGpuTileEvictions);
        snprintf(l12, sizeof(l12), "Scene metadata CPU: %.0f/%.0f KiB | Backing %.0f KiB | %u pending | %llu evictions",
            (double)st.sceneMetadataResidentBytes / 1024.0,
            (double)st.sceneMetadataCacheBudgetBytes / 1024.0,
            (double)st.sceneMetadataBackingBytes / 1024.0,
            st.pendingSceneMetadataCells,
            (unsigned long long)st.sceneMetadataEvictions);
        snprintf(l13, sizeof(l13), "World total CPU %.2f/%.0f MiB | GPU %.2f/%.0f MiB | backing %.2f MiB",
            (double)st.worldCpuResidentBytes / (1024.0 * 1024.0),
            (double)st.worldCpuResidentBudgetBytes / (1024.0 * 1024.0),
            (double)st.worldGpuResidentBytes / (1024.0 * 1024.0),
            (double)st.worldGpuResidentBudgetBytes / (1024.0 * 1024.0),
            (double)st.worldCpuBackingStoreBytes / (1024.0 * 1024.0));
        snprintf(l14, sizeof(l14), "CPU ms: terrain %.2f | veg %.2f | shadow %.2f | height %.2f | residency %.2f",
            st.cpuTerrainMs, st.cpuVegetationMs, st.cpuShadowMs, st.cpuHeightStreamingMs, st.cpuResidencyMs);
        snprintf(l15, sizeof(l15), "Editor ms: total %.2f | msg %.2f | upd %.2f | prep %.2f | render %.2f",
            g_frameTiming.totalMs, g_frameTiming.msgMs, g_frameTiming.updateMs, g_frameTiming.scenePrepMs, g_frameTiming.rendererMs);
        snprintf(l16, sizeof(l16), "Editor ms: ui %.2f | imgui %.2f | present %.2f | (prev frame)",
            g_frameTiming.editorUiMs, g_frameTiming.imguiRenderMs, g_frameTiming.presentMs);
        char l17[320];
        snprintf(l17, sizeof(l17),
            "CLOD: objs %u/%u (fallback %u, invalid %u) | vis clusters %u | culled %u | visited %u | refined %u | transitions %u | sel %.3f ms | max err %.2f px | state %llu obj / %llu B",
            st.clodObjectsRendered, st.clodObjectsConsidered, st.clodObjectsFallback, st.clodInvalidSelections,
            st.clodVisibleClusters, st.clodFrustumCulledClusters, st.clodVisitedNodes, st.clodRefinedNodes,
            st.clodTransitionNodes, st.clodSelectionCpuMs, st.clodMaxScreenSpaceError,
            static_cast<unsigned long long>(st.clodSelectionStateObjects),
            static_cast<unsigned long long>(st.clodSelectionStateBytes));
        snprintf(l18, sizeof(l18),
            "HLOD %s | cand %u req %u pend %u ready %u fail %u | rendered cells %u draws %u tris %llu | miss %u notready %u covReject %u empty %u | cpu %.2f/%.2f MiB ev %llu | gpu %.2f/%.2f MiB ev %llu | sel %.3fms up %.3fms %lluB",
            st.hlodEnabled ? "ON" : "OFF",
            st.hlodVisibleCandidates, st.hlodRequests, st.hlodPendingBuilds, st.hlodReadyProxies, st.hlodBuildFailures,
            st.hlodRenderedCells, st.hlodRenderedDrawCalls, static_cast<unsigned long long>(st.hlodRenderedTriangles),
            st.hlodFallbackMissing, st.hlodFallbackNotReady, st.hlodCoverageRejected, st.hlodEmptyCells,
            (double)st.hlodCpuCacheBytes / (1024.0 * 1024.0), (double)st.hlodCpuCacheBudgetBytes / (1024.0 * 1024.0), static_cast<unsigned long long>(st.hlodCpuCacheEvictions),
            (double)st.hlodGpuBytes / (1024.0 * 1024.0), (double)st.hlodGpuBudgetBytes / (1024.0 * 1024.0), static_cast<unsigned long long>(st.hlodGpuEvictions),
            st.hlodSelectCpuMs, st.hlodUploadCpuMs, static_cast<unsigned long long>(st.hlodUploadBytesThisFrame));
        char l19[420];
        snprintf(l19, sizeof(l19),
            "Imported Inst %s (F8) | submitted %u vis %u rend %u | batches %u instDC %u fallbackDC %u fallbackObj %u | frustumCull %u distCull %u capCull %u | tris %llu | instBuf %.2f/%.2f MiB up %.1f KB realloc %llu | batch %.2fms cull %.2fms submit %.2fms",
            st.importedInstancingEnabled ? "ON" : "OFF",
            st.importedInstancesSubmitted, st.importedInstancesVisible, st.importedInstancesRendered,
            st.importedBatches, st.importedInstancedDrawCalls, st.importedFallbackDrawCalls, st.importedFallbackObjects,
            st.importedInstancesFrustumCulled, st.importedInstancesDistanceCulled, st.importedCulledByCapacity,
            static_cast<unsigned long long>(st.importedRenderedTriangles),
            (double)st.importedInstanceBufferBytes / (1024.0 * 1024.0),
            (double)st.importedInstanceBufferBudgetBytes / (1024.0 * 1024.0),
            (double)st.importedInstanceUploadBytesThisFrame / 1024.0,
            static_cast<unsigned long long>(st.importedInstanceReallocations),
            st.importedBatchCpuMs, st.importedCullCpuMs, st.importedSubmitCpuMs);
        snprintf(l20, sizeof(l20),
            "Textures/PBR: req %u dec %u up %u | up %.2f/%.2f MiB frame (bud %.1f) | total %.1f MiB | miss %u fallback %u | skipBudget %u skipSize %u | mats %u pbrActive %u | stream %s",
            st.texturesRequestedThisFrame, st.texturesDecodedThisFrame, st.texturesUploadedThisFrame,
            (double)st.textureBytesUploadedThisFrame / (1024.0 * 1024.0),
            (double)st.texturePendingUploadBytes / (1024.0 * 1024.0),
            (double)st.textureUploadBudgetBytesPerFrame / (1024.0 * 1024.0),
            (double)st.textureBytesUploadedTotal / (1024.0 * 1024.0),
            st.missingMaterialTextures, st.fallbackMaterialBindings,
            st.textureUploadsSkippedByBudget, st.textureLoadsSkippedBySizeLimit,
            st.materialTableCount, st.pbrMaterialsActive,
            st.textureStreamingDisabled ? "OFF" : "ON");
        snprintf(l20b, sizeof(l20b),
            "Tex mip/progressive: full4K %u partial %u fallback %u | 4K %u 2K %u <=1K %u | upgrades +%u/-%u (total +%llu/-%llu) | defer bud %u mem %u | q %u",
            st.fullTexture4KResidentCount, st.partialMipResidentCount, st.texturesFallbackOnly,
            st.textureResident4KCount, st.textureResident2KCount, st.textureResident1KOrLessCount,
            st.textureResidentMipUpgradesThisFrame, st.textureResidentMipDowngradesThisFrame,
            (unsigned long long)st.textureResidentMipUpgradesTotal, (unsigned long long)st.textureResidentMipDowngradesTotal,
            st.textureMipUpgradesDeferredBudget, st.textureMipUpgradesDeferredMemory, st.textureUpgradeQueueDepth);
        snprintf(l20c, sizeof(l20c),
            "Tex mem/vis: decodedCPU %.2f/%.2f MiB (actual/config cap) | pendUp %.2f/%.2f MiB | visTex %u matVis %u visReq %.2f MiB visRes %.2f MiB | maxDim %u cache %u/%u | decodeQ %u done %u | unsupportedPBRdraws %u",
            (double)st.textureDecodedCpuBytes / (1024.0 * 1024.0),
            (double)st.textureDecodedCpuBudgetBytes / (1024.0 * 1024.0),
            (double)st.texturePendingUploadBytes / (1024.0 * 1024.0),
            (double)st.texturePendingUploadBudgetBytesConfig / (1024.0 * 1024.0),
            st.textureVisibleTexturesThisFrame, st.textureUniqueMaterialsVisibleThisFrame,
            (double)st.textureVisibleRequestedBytesThisFrame / (1024.0 * 1024.0),
            (double)st.textureVisibleResidentBytesThisFrame / (1024.0 * 1024.0),
            st.textureMaxDimension, st.textureCount, st.textureMaxCacheEntries,
            st.textureDecodeJobsQueued, st.textureDecodeJobsCompletedThisFrame,
            st.unsupportedPbrTexturePathDraws);
        const char* benchPhase = "Idle";
        switch (g_bench4k.phase) {
        case Benchmark4KState::Phase::LoadingManifest: benchPhase = "LoadingManifest"; break;
        case Benchmark4KState::Phase::PreloadingMeshes: benchPhase = "PreloadingMeshes"; break;
        case Benchmark4KState::Phase::Warmup: benchPhase = "Warmup"; break;
        case Benchmark4KState::Phase::Sampling: benchPhase = "Sampling"; break;
        case Benchmark4KState::Phase::Completed: benchPhase = "Completed"; break;
        case Benchmark4KState::Phase::Cancelled: benchPhase = "Cancelled"; break;
        case Benchmark4KState::Phase::Failed: benchPhase = "Failed"; break;
        default: break;
        }
        if (Benchmark4KNotificationVisible())
            snprintf(l21, sizeof(l21),
                "4K Bench(F4): %s | case %d/%d | %s | report %s",
                benchPhase,
                (int)g_bench4k.results.size(), (int)g_bench4k.cases.size(),
                g_bench4k.statusLine.empty() ? "-" : g_bench4k.statusLine.c_str(),
                g_bench4k.reportPathTxt.empty() ? "(none)" : g_bench4k.reportPathTxt.c_str());
        else
            snprintf(l21, sizeof(l21), "4K Bench(F4): Idle");
        float w = TW(R13, l1);
        w = ImMax(w, TW(R13, l2));
        w = ImMax(w, TW(R13, l3));
        w = ImMax(w, TW(R13, l4));
        w = ImMax(w, TW(R13, l5));
        w = ImMax(w, TW(R13, l6));
        w = ImMax(w, TW(R13, l7));
        w = ImMax(w, TW(R13, l8));
        w = ImMax(w, TW(R13, l9));
        w = ImMax(w, TW(R13, l10));
        w = ImMax(w, TW(R13, l11));
        w = ImMax(w, TW(R13, l12));
        w = ImMax(w, TW(R13, l13));
        w = ImMax(w, TW(R13, l14));
        w = ImMax(w, TW(R13, l15));
        w = ImMax(w, TW(R13, l16));
        w = ImMax(w, TW(R13, l17));
        w = ImMax(w, TW(R13, l18));
        w = ImMax(w, TW(R13, l19));
        w = ImMax(w, TW(R13, l20));
        w = ImMax(w, TW(R13, l20b));
        w = ImMax(w, TW(R13, l20c));
        w = ImMax(w, TW(R13, l21));
        w += 20.0f;
        dl->AddRectFilled(ImVec2(mn.x + 10, mn.y + 10), ImVec2(mn.x + 10 + w, mn.y + 478), IM_COL32(8, 10, 16, 190), 4.0f);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 24), K::TextHi, l1);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 44), K::TextHi, l2);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 64), K::TextHi, l3);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 84), K::TextHi, l4);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 104), K::TextHi, l5);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 124), K::TextHi, l6);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 144), K::TextHi, l7);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 164), K::TextHi, l8);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 184), K::TextHi, l9);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 204), K::TextHi, l10);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 224), K::TextHi, l11);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 244), K::TextHi, l12);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 264), K::TextHi, l13);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 284), K::TextHi, l14);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 304), K::TextHi, l15);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 324), K::TextHi, l16);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 344), K::TextHi, l17);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 364), K::TextHi, l18);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 384), K::TextHi, l19);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 404), K::TextHi, l20);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 424), K::TextHi, l20b);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 444), K::TextHi, l20c);
        Txt(dl, R13, ImVec2(mn.x + 20, mn.y + 464), K::TextHi, l21);
    }
}

static void DrawViewport(float ex, float ey)
{
    if (BeginPanel("##Viewport", ImVec2(268, 99), ImVec2(1115 + ex, 587 + ey), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        DrawViewportContent(dl, ImVec2(269, 126), ImVec2(1382 + ex, 685 + ey));
        // tab bar
        dl->AddRectFilled(ImVec2(269, 100), ImVec2(1382 + ex, 127), K::Head, 3.0f, ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(269, 126.5f), ImVec2(1382 + ex, 126.5f), K::Border);

        struct Tab { float x0, x1, icon, text, close; const char* name; };
        static const Tab tabs[3] = {
            { 273, 378, 288, 302, 365, "Scene" },{ 391, 488, 402, 416, 476, "Game" },{ 500, 620, 512, 523, -1, "Asset Browser" },
        };
        for (int i = 0; i < 3; ++i)
        {
            const Tab& t = tabs[i];
            const bool on = (g_viewTab == i);
            ImGui::PushID(i);
            ImGui::SetCursorScreenPos(ImVec2(t.x0, 100));
            ImGui::InvisibleButton("tab", ImVec2(t.x1 - t.x0, 26));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) g_viewTab = i;
            ImGui::PopID();
            if (on) dl->AddRectFilled(ImVec2(t.x0, 100), ImVec2(t.x1, 126), K::TabOn, 4.0f, ImDrawFlags_RoundCornersTop);
            else if (hov) dl->AddRectFilled(ImVec2(t.x0, 100), ImVec2(t.x1, 126), K::Hover, 4.0f, ImDrawFlags_RoundCornersTop);
            const ImU32 col = on ? K::TextHi : K::TabOff;
            const ImVec2 ic(t.icon, 113);
            if (i == 0) IcoCube(dl, ic, 7.0f, col, false); else if (i == 1) IcoGamepad(dl, ic, col); else IcoGrid(dl, ic, col);
            Txt(dl, R13, ImVec2(t.text, 113), col, t.name);
            if (t.close > 0) IcoX(dl, ImVec2(t.close, 113), 4.0f, K::Label, 1.3f);
            static const char* const kTabTips[3] = { "Scene View - editor camera", "Game View - through the MainCamera", "Asset Browser" };
            TipAt(ic, 9, kTabTips[i]);
            if (t.close > 0) TipAt(ImVec2(t.close, 113), 8, "Close tab");
        }
        IcoX(dl, ImVec2(1369 + ex, 113), 4.5f, K::Label);
        TipAt(ImVec2(1369 + ex, 113), 9, "Close panel");

        // Multi-scene switcher pills (right side of Viewport tab bar)
        float sx = 635.0f;
        const float maxRight = 1348.0f + ex;
        for (int si = 0; si < (int)g_scenes.size(); ++si)
        {
            const std::string lbl = g_scenes[si].name + (g_scenes[si].dirty ? "*" : "");
            const float pillW = TW(R125, lbl.c_str()) + (g_scenes.size() > 1 ? 28.0f : 16.0f);
            if (sx + pillW + 24.0f > maxRight) break;

            const bool activeSc = (si == g_activeSceneIdx);
            const ImVec2 pmin(sx, 103.0f), pmax(sx + pillW, 123.0f);
            ImGui::PushID(400 + si);
            ImGui::SetCursorScreenPos(pmin);
            ImGui::InvisibleButton("sc_tab", ImVec2(pillW, 20.0f));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) SwitchToScene(si);
            if (activeSc) dl->AddRectFilled(pmin, pmax, IM_COL32(48, 36, 86, 255), 3.0f);
            else if (hov) dl->AddRectFilled(pmin, pmax, K::Hover, 3.0f);
            else          dl->AddRectFilled(pmin, pmax, IM_COL32(20, 23, 33, 255), 3.0f);
            Txt(dl, R125, ImVec2(sx + 8.0f, 113.0f), activeSc ? K::TextHi : K::TabOff, lbl.c_str());

            if (g_scenes.size() > 1)
            {
                const ImVec2 cxPos(pmax.x - 10.0f, 113.0f);
                ImGui::SetCursorScreenPos(ImVec2(cxPos.x - 6.0f, 105.0f));
                ImGui::InvisibleButton("sc_cls", ImVec2(12.0f, 16.0f));
                if (ImGui::IsItemClicked())
                {
                    ImGui::PopID();
                    CloseSceneTab(si);
                    break;
                }
                IcoX(dl, cxPos, 3.2f, ImGui::IsItemHovered() ? K::TextHi : K::Label, 1.2f);
                TipAt(cxPos, 6, "Close scene tab");
            }
            ImGui::PopID();
            sx += pillW + 4.0f;
        }
        if (sx + 22.0f <= maxRight)
        {
            const ImVec2 pmin(sx, 103.0f), pmax(sx + 20.0f, 123.0f);
            ImGui::SetCursorScreenPos(pmin);
            ImGui::InvisibleButton("##new_sc_tab", ImVec2(20.0f, 20.0f));
            if (ImGui::IsItemHovered()) dl->AddRectFilled(pmin, pmax, K::Hover, 3.0f);
            if (ImGui::IsItemClicked()) ActionNewScene();
            dl->AddLine(ImVec2(sx + 10.0f, 108.0f), ImVec2(sx + 10.0f, 118.0f), K::Text, 1.4f);
            dl->AddLine(ImVec2(sx + 5.0f, 113.0f), ImVec2(sx + 15.0f, 113.0f), K::Text, 1.4f);
            TipAt(ImVec2(sx + 10.0f, 113.0f), 9, "New Scene (Ctrl+N)");
        }
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Inspector
// ----------------------------------------------------------------------------
static ob::ObjID g_inspNameObjId = 0;
static char      g_inspNameBuf[128] = "";
static ob::SceneSnapshot g_inspNameSnap;
static bool      g_inspNameHasSnap = false;
static ImGuiID   g_regionEditId = 0;
static int64_t   g_regionEditBefore = 0;
static ob::SceneSnapshot g_regionEditSnap;
static bool      g_regionEditHasSnap = false;

static void RegionCoordinateInput(ImDrawList* dl, ob::SceneDocument& doc,
    ob::SceneObjectData& object, const char* id, const char* axis,
    int64_t* value, ImVec2 labelPos, ImVec2 inputPos)
{
    Txt(dl, R13, labelPos, K::Label, axis);
    ImGui::PushID(static_cast<int>(object.id));
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(inputPos);
    ImGui::SetNextItemWidth(130.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, K::Field);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(28, 32, 44, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(34, 38, 54, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, K::TextHi);
    const ImGuiID widgetId = ImGui::GetID("##value");
    ImGui::InputScalar("##value", ImGuiDataType_S64, value, nullptr, nullptr, "%lld");
    if (ImGui::IsItemActivated())
    {
        g_regionEditId = widgetId;
        g_regionEditBefore = *value;
        g_regionEditSnap = ob::CaptureSnapshot(doc, "Edit World Region");
        g_regionEditHasSnap = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit() && g_regionEditHasSnap &&
        g_regionEditId == widgetId)
    {
        if (*value != g_regionEditBefore)
            ob::PushUndoSnapshot(doc, g_regionEditSnap);
        g_regionEditHasSnap = false;
        g_regionEditId = 0;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    ImGui::PopID();
}

static void DrawInspector(float ex, float ey)
{
    const ImVec2 pos(1390 + ex, 99), size(275, 613 + ey);
    if (BeginPanel("##Inspector", pos, size, 0, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float sc = ImGui::GetScrollY();
        const ImVec2 off(ex, -sc);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };

        ImGui::PushClipRect(ImVec2(pos.x + 1, pos.y + 28), ImVec2(pos.x + size.x - 1, pos.y + size.y - 1), true);

        ob::SceneDocument& doc = ActiveScene();
        ob::SceneObjectData* o = ob::FindObj(doc, doc.selectedId);

        // object row
        static bool sceneActive = true;
        dl->AddRectFilled(P(1397, 134), P(1658, 164), IM_COL32(21, 24, 33, 255), 4.0f);
        IcoCube(dl, P(1414, 149), 11.0f, K::Blue, o && o->hasMesh);
        TipAt(P(1414, 149), 11, ObjectTypeLabel(o));

        if (o)
        {
            if (g_inspNameObjId != o->id)
            {
                g_inspNameObjId = o->id;
                snprintf(g_inspNameBuf, sizeof(g_inspNameBuf), "%s", o->name.c_str());
                g_inspNameHasSnap = false;
            }
            else if (!ImGui::IsAnyItemActive())
            {
                snprintf(g_inspNameBuf, sizeof(g_inspNameBuf), "%s", o->name.c_str());
            }

#if IMGUI_VERSION_NUM >= 19200
            ImGui::PushFont(SB15.f, SB15.s);
#else
            ImGui::PushFont(SB15.f);
#endif
            ImGui::SetCursorScreenPos(P(1434, 136));
            ImGui::SetNextItemWidth(190.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(30, 34, 48, 255));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(34, 38, 54, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, K::TextHi);
            const bool nameEnter = ImGui::InputText("##obj_name", g_inspNameBuf, sizeof(g_inspNameBuf),
                ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::IsItemActivated())
            {
                g_inspNameSnap = ob::CaptureSnapshot(doc, "Rename GameObject");
                g_inspNameHasSnap = true;
            }
            const bool nameDeact = ImGui::IsItemDeactivated();
            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);
            ImGui::PopFont();

            if ((nameEnter || nameDeact) && g_inspNameBuf[0] != 0 && o->name != g_inspNameBuf)
            {
                if (g_inspNameHasSnap)
                {
                    ob::PushUndoSnapshot(doc, g_inspNameSnap);
                    g_inspNameHasSnap = false;
                }
                o->name = g_inspNameBuf;
            }
            else if (nameDeact)
            {
                g_inspNameHasSnap = false;
            }

            CheckBox("##active", dl, P(1642, 149), &o->active, "Toggle Active");
        }
        else
        {
            g_inspNameObjId = 0;
            Txt(dl, SB15, P(1438, 149), K::TextHi, doc.name.c_str());
            CheckBox("##active", dl, P(1642, 149), &sceneActive, nullptr);
        }
        TipAt(P(1642, 149), 10, "Active - enable / disable this object");

        // section header: chevron, icon, title, optional remove 'X'
        auto Header = [&](int slot, int icon, float cy, const char* title, bool removable, bool* outRemoved) -> bool
            {
                ImGui::PushID(slot + 50);
                if (removable)
                {
                    const ImVec2 xPos = P(1644, cy);
                    ImGui::SetCursorScreenPos(ImVec2(xPos.x - 8, xPos.y - 8));
                    ImGui::InvisibleButton("rem", ImVec2(16, 16));
                    if (ImGui::IsItemClicked() && outRemoved) *outRemoved = true;
                    TipAt(xPos, 9, "Remove component");
                }
                ImGui::SetCursorScreenPos(P(1396, cy - 14));
                ImGui::InvisibleButton("hdr", ImVec2(removable ? 236.0f : 262.0f, 28));
                if (ImGui::IsItemClicked()) g_secOpen[slot] = !g_secOpen[slot];
                if (ImGui::IsItemHovered()) dl->AddRectFilled(P(1396, cy - 14), P(1658, cy + 14), K::Hover, 3.0f);
                ImGui::PopID();

                IcoChev(dl, P(1405, cy), 4.0f, K::Label, g_secOpen[slot]);
                SecIcon(dl, icon, P(1424, cy), K::Icon);
                Txt(dl, SB135, P(1438, cy), K::TextHi, title);
                if (removable)
                    IcoX(dl, P(1644, cy), 4.5f, K::Label, 1.3f);
                TipAt(P(1405, cy), 9, g_secOpen[slot] ? "Collapse" : "Expand");
                TipAt(P(1424, cy), 9, title);
                return g_secOpen[slot];
            };

        float curY = 188.0f;
        if (o)
        {
            // ---- Transform (every object) ----
            if (Header(0, 0, curY, "Transform", false, nullptr))
            {
                const float positionBefore[3] = { o->pos[0], o->pos[1], o->pos[2] };
                const float rowOffsets[3] = { 37.0f, 67.0f, 97.0f };
                const char* names[3] = { "Position", "Rotation", "Scale" };
                float* vals[3] = { o->pos, o->rot, o->scl };
                const float speed[3] = { 0.02f, 0.5f, 0.01f };
                const char* axes[3] = { "X", "Y", "Z" };
                for (int r = 0; r < 3; ++r)
                {
                    const float cy = curY + rowOffsets[r];
                    Txt(dl, R13, P(1402, cy), K::Label, names[r]);
                    for (int c = 0; c < 3; ++c)
                    {
                        char id[16];
                        snprintf(id, sizeof(id), "##tf%d%d", r, c);
                        DragCell(dl, id, P(1463 + c * 63.0f, cy - 11), ImVec2(61, 22), &vals[r][c], "%.3f", speed[r], axes[c], 15, false,
                            r == 2 ? 0.001f : -FLT_MAX, FLT_MAX);
                    }
                }
                if (o->hasWorldPosition)
                {
                    ob::WorldPosition adjusted = o->worldPosition;
                    if (adjusted.AddOffset(ob::Vec3d(
                        static_cast<double>(o->pos[0]) - positionBefore[0],
                        static_cast<double>(o->pos[1]) - positionBefore[1],
                        static_cast<double>(o->pos[2]) - positionBefore[2])))
                    {
                        o->worldPosition = adjusted;
                        o->pos[0] = static_cast<float>(adjusted.local.x);
                        o->pos[1] = static_cast<float>(adjusted.local.y);
                        o->pos[2] = static_cast<float>(adjusted.local.z);
                    }
                    else
                    {
                        o->pos[0] = positionBefore[0];
                        o->pos[1] = positionBefore[1];
                        o->pos[2] = positionBefore[2];
                    }
                }
                curY += 134.0f;

                if (o->parentId == 0)
                {
                    const bool wasRegionPosition = o->hasWorldPosition;
                    CheckBox("##large_world_position", dl, P(1414, curY + 7.0f),
                        &o->hasWorldPosition, "Toggle Large-World Position");
                    Txt(dl, R13, P(1438, curY + 7.0f), K::Label, "Large-world position");
                    if (!wasRegionPosition && o->hasWorldPosition)
                    {
                        ob::WorldPosition created;
                        if (ob::WorldPosition::TryFromAbsolute(ob::Vec3d(
                            o->pos[0], o->pos[1], o->pos[2]), created))
                        {
                            o->worldPosition = created;
                            o->pos[0] = static_cast<float>(created.local.x);
                            o->pos[1] = static_cast<float>(created.local.y);
                            o->pos[2] = static_cast<float>(created.local.z);
                        }
                        else
                        {
                            o->hasWorldPosition = false;
                        }
                    }

                    if (o->hasWorldPosition)
                    {
                        RegionCoordinateInput(dl, doc, *o, "region_x", "Region X",
                            &o->worldPosition.regionX, P(1402, curY + 43.0f), P(1515, curY + 31.0f));
                        RegionCoordinateInput(dl, doc, *o, "region_y", "Region Y",
                            &o->worldPosition.regionY, P(1402, curY + 73.0f), P(1515, curY + 61.0f));
                        RegionCoordinateInput(dl, doc, *o, "region_z", "Region Z",
                            &o->worldPosition.regionZ, P(1402, curY + 103.0f), P(1515, curY + 91.0f));
                        curY += 126.0f;
                    }
                    else
                    {
                        curY += 38.0f;
                    }
                }
                else
                {
                    Txt(dl, R125, P(1402, curY + 7.0f), K::Dim,
                        "Child position follows its parent region");
                    curY += 38.0f;
                }
            }
            else curY += 34.0f;

            // ---- Camera component ----
            if (o->hasCamera)
            {
                bool remCam = false;
                const bool open = Header(1, 2, curY, "Camera", true, &remCam);
                if (remCam)
                {
                    ob::PushUndo(doc, "Remove Camera");
                    o->hasCamera = false;
                }
                else if (open)
                {
                    Txt(dl, R13, P(1402, curY + 35), K::Label, "Field Of View");
                    DragCell(dl, "##fov", P(1515, curY + 24), ImVec2(135, 22), &o->fov, "%.1f", 0.1f, nullptr, 6, true, 1.0f, 179.0f);
                    Txt(dl, R13, P(1402, curY + 66), K::Label, "Near Clip");
                    DragCell(dl, "##near", P(1515, curY + 55), ImVec2(135, 22), &o->nearClip, "%.2f", 0.01f, nullptr, 6, true, 0.01f, 1000.0f);
                    Txt(dl, R13, P(1402, curY + 96), K::Label, "Far Clip");
                    DragCell(dl, "##far", P(1515, curY + 85), ImVec2(135, 22), &o->farClip, "%.1f", 1.0f, nullptr, 6, true, 1.0f, 100000.0f);
                    if (o->farClip < o->nearClip + 0.01f) o->farClip = o->nearClip + 0.01f;
                    curY += 128.0f;
                }
                else curY += 34.0f;
            }

            // ---- Light component ----
            if (o->hasLight)
            {
                bool remLight = false;
                const bool open = Header(2, 4, curY, "Light", true, &remLight);
                if (remLight)
                {
                    ob::PushUndo(doc, "Remove Light");
                    o->hasLight = false;
                }
                else if (open)
                {
                    static const char* types[] = { "Directional" };
                    Txt(dl, R13, P(1402, curY + 35), K::Label, "Type");
                    Dropdown(dl, "##ltype", P(1515, curY + 24), ImVec2(135, 22), types, 1, &o->lightType);
                    Txt(dl, R13, P(1402, curY + 66), K::Label, "Color");
                    ColorSwatch(dl, "##lcolor", P(1515, curY + 55), ImVec2(135, 22), o->lightColor);
                    Txt(dl, R13, P(1402, curY + 96), K::Label, "Intensity");
                    DragCell(dl, "##lint", P(1515, curY + 85), ImVec2(135, 22), &o->intensity, "%.2f", 0.01f, nullptr, 6, true, 0.0f, 100.0f);
                    curY += 128.0f;
                }
                else curY += 34.0f;
            }

            // ---- Mesh Renderer component ----
            if (o->hasMesh)
            {
                bool remMesh = false;
                const bool open = Header(3, 1, curY, "Mesh Renderer", true, &remMesh);
                if (remMesh)
                {
                    ob::PushUndo(doc, "Remove Mesh Renderer");
                    o->hasMesh = false;
                }
                else if (open)
                {
                    Txt(dl, R13, P(1402, curY + 35), K::Label, "Mesh");
                    const int previousPrimitive = o->meshIdx;
                    Dropdown(dl, "##mesh", P(1515, curY + 24), ImVec2(135, 22), ob::kPrimitiveNames, ob::PRIM_COUNT, &o->meshIdx);
                    if (o->meshIdx != previousPrimitive)
                        o->meshAssetPath.clear();

                    const ImVec2 assetMin = P(1515, curY + 55);
                    const ImVec2 assetMax = P(1650, curY + 77);
                    ImGui::SetCursorScreenPos(assetMin);
                    ImGui::InvisibleButton("##mesh_asset_browse", ImVec2(assetMax.x - assetMin.x, assetMax.y - assetMin.y));
                    const bool assetBrowseHov = ImGui::IsItemHovered();
                    if (ImGui::IsItemClicked())
                        ActionImportObjMeshDialog();
                    dl->AddRectFilled(assetMin, assetMax, assetBrowseHov ? IM_COL32(42, 48, 70, 255) : IM_COL32(28, 32, 46, 255), 3.0f);
                    dl->AddRect(assetMin, assetMax, K::Border, 3.0f);
                    const std::string assetButtonText = o->meshAssetPath.empty()
                        ? "Choose OBJ Mesh..."
                        : std::filesystem::path(o->meshAssetPath).filename().string();
                    std::string shortAssetLabel = assetButtonText;
                    const float labelWidth = assetMax.x - assetMin.x - 10.0f;
                    const float ellipsisWidth = TW(R13, "...");
                    bool labelTruncated = false;
                    while (!shortAssetLabel.empty() && TW(R13, shortAssetLabel.c_str()) > labelWidth)
                    {
                        shortAssetLabel.pop_back();
                        labelTruncated = true;
                    }
                    if (labelTruncated)
                    {
                        while (!shortAssetLabel.empty() &&
                            TW(R13, shortAssetLabel.c_str()) + ellipsisWidth > labelWidth)
                            shortAssetLabel.pop_back();
                        shortAssetLabel += "...";
                    }
                    TextFit(dl, R13, assetMin.x + 5.0f, (assetMin.y + assetMax.y) * 0.5f,
                        labelWidth, shortAssetLabel.c_str(), K::TextHi);

                    Txt(dl, R13, P(1402, curY + 96), K::Label, "Color");
                    ColorSwatch(dl, "##mcolor", P(1515, curY + 85), ImVec2(135, 22), o->meshColor);
                    Txt(dl, R13, P(1402, curY + 126), K::Label, "Opacity");
                    const float previousOpacity = o->meshOpacity;
                    DragCell(dl, "##mopacity", P(1515, curY + 115), ImVec2(135, 22), &o->meshOpacity,
                        "%.2f", 0.005f, nullptr, 6, true, 0.0f, 1.0f);
                    if (o->meshOpacity != previousOpacity)
                        doc.dirty = true;

                    // Build live texture/material name list from renderer cache
                    int texCount = g_renderer.TextureCount();
                    std::vector<const char*> texNames;
                    texNames.reserve(texCount);
                    for (int i = 0; i < texCount; ++i)
                        texNames.push_back(g_renderer.TextureName(i));
                    Txt(dl, R13, P(1402, curY + 156), K::Label, "Material");
                    // Store the material by asset path in the scene. Renderer IDs
                    // are session-local and must be resolved again after loading.
                    int resolvedMatId = o->materialTexturePath.empty()
                        ? 0 : g_renderer.LoadTexture(o->materialTexturePath.c_str());
                    const int currentMatId = resolvedMatId;
                    int selectedMatId = resolvedMatId < 0 ? -1 : resolvedMatId;
                    Dropdown(dl, "##mat", P(1515, curY + 145), ImVec2(135, 22), texNames.data(), texCount, &selectedMatId);
                    if (selectedMatId != currentMatId)
                    {
                        o->matIdx = selectedMatId;
                        o->materialTexturePath = selectedMatId > 0
                            ? g_renderer.TextureName(selectedMatId) : std::string();
                        doc.dirty = true;
                    }
                    else
                    {
                        o->matIdx = currentMatId < 0 ? 0 : currentMatId;
                    }

                    // Browse button for new texture
                    const ImVec2 browseMin = P(1515, curY + 175);
                    const ImVec2 browseMax = P(1650, curY + 197);
                    ImGui::SetCursorScreenPos(browseMin);
                    ImGui::InvisibleButton("##tex_browse", ImVec2(browseMax.x - browseMin.x, browseMax.y - browseMin.y));
                    const bool browseHov = ImGui::IsItemHovered();
                    if (ImGui::IsItemClicked())
                    {
                        char fileBuf[MAX_PATH] = "";
                        OPENFILENAMEA ofn = {};
                        ofn.lStructSize = sizeof(ofn);
                        ofn.hwndOwner = g_hwnd;
                        ofn.lpstrFilter = "Textures (*.png;*.jpg;*.dds;*.tga;*.bmp)\0*.png;*.jpg;*.dds;*.tga;*.bmp\0All Files (*.*)\0*.*\0";
                        ofn.lpstrFile = fileBuf;
                        ofn.nMaxFile = MAX_PATH;
                        ofn.lpstrInitialDir = g_scenesDir.c_str();
                        ofn.Flags = OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
                        if (GetOpenFileNameA(&ofn))
                        {
                            int idx = g_renderer.LoadTexture(fileBuf);
                            if (idx >= 0)
                            {
                                ob::PushUndo(doc, "Change Material Texture");
                                o->matIdx = idx;
                                o->materialTexturePath = idx > 0
                                    ? g_renderer.TextureName(idx) : std::string();
                                doc.dirty = true;
                            }
                        }
                    }
                    dl->AddRectFilled(browseMin, browseMax, browseHov ? IM_COL32(42, 48, 70, 255) : IM_COL32(28, 32, 46, 255), 3.0f);
                    dl->AddRect(browseMin, browseMax, K::Border, 3.0f);
                    const char* browseTxt = "Browse...";
                    Txt(dl, R13, ImVec2((browseMin.x + browseMax.x - TW(R13, browseTxt)) * 0.5f, (browseMin.y + browseMax.y) * 0.5f), K::TextHi, browseTxt);

                    Txt(dl, R13, P(1402, curY + 206), K::Label, "Cast Shadows");
                    CheckBox("##cast", dl, P(1524, curY + 206), &o->cast, "Toggle Cast Shadows");
                    Txt(dl, R13, P(1402, curY + 234), K::Label, "Receive Shadows");
                    CheckBox("##recv", dl, P(1524, curY + 234), &o->recv, "Toggle Receive Shadows");
                    curY += 264.0f;
                }
                else curY += 34.0f;
            }

            // ---- Rigidbody component ----
            if (o->hasPhysicsBody)
            {
                bool remBody = false;
                const bool open = Header(4, 3, curY, "Rigidbody", true, &remBody);
                if (remBody)
                {
                    ob::PushUndo(doc, "Remove Rigidbody");
                    o->hasPhysicsBody = false;
                }
                else if (open)
                {
                    static const char* bodyTypes[] = { "Static", "Dynamic", "Kinematic" };
                    Txt(dl, R13, P(1402, curY + 35), K::Label, "Body Type");
                    Dropdown(dl, "##p_body_type", P(1515, curY + 24), ImVec2(135, 22), bodyTypes, 3, &o->physicsBodyType);

                    Txt(dl, R13, P(1402, curY + 66), K::Label, "Mass");
                    DragCell(dl, "##p_mass", P(1515, curY + 55), ImVec2(135, 22), &o->physicsMass, "%.3f", 0.01f, nullptr, 6, true, 0.001f, 100000.0f);

                    Txt(dl, R13, P(1402, curY + 96), K::Label, "Use Gravity");
                    CheckBox("##p_use_gravity", dl, P(1524, curY + 96), &o->physicsUseGravity, "Toggle Gravity");

                    Txt(dl, R13, P(1402, curY + 126), K::Label, "Gravity Scale");
                    DragCell(dl, "##p_gravity_scale", P(1515, curY + 115), ImVec2(135, 22), &o->physicsGravityScale, "%.2f", 0.01f, nullptr, 6, true, -100.0f, 100.0f);

                    Txt(dl, R13, P(1402, curY + 156), K::Label, "Damping");
                    DragCell(dl, "##p_damping", P(1515, curY + 145), ImVec2(135, 22), &o->physicsLinearDamping, "%.3f", 0.001f, nullptr, 6, true, 0.0f, 10.0f);

                    Txt(dl, R13, P(1402, curY + 186), K::Label, "Restitution");
                    DragCell(dl, "##p_restitution", P(1515, curY + 175), ImVec2(135, 22), &o->physicsRestitution, "%.2f", 0.01f, nullptr, 6, true, 0.0f, 1.0f);

                    if (g_playing && g_physicsRuntimeValid)
                    {
                        const uint32_t bodyId = g_physicsRuntime.BodyIdForObject(o->id);
                        const ob::PhysicsBody* rb = bodyId ? g_physicsRuntime.World().FindBody(bodyId) : nullptr;
                        if (rb)
                        {
                            char line[160];
                            snprintf(line, sizeof(line), "Runtime Vel: %.2f %.2f %.2f", rb->velocity.x, rb->velocity.y, rb->velocity.z);
                            Txt(dl, R125, P(1402, curY + 214), K::Dim, line);
                        }
                    }

                    curY += 236.0f;
                }
                else curY += 34.0f;
            }

            // ---- Collider component ----
            if (o->hasCollider)
            {
                bool remCol = false;
                const bool open = Header(5, 3, curY, "Collider", true, &remCol);
                if (remCol)
                {
                    ob::PushUndo(doc, "Remove Collider");
                    o->hasCollider = false;
                }
                else if (open)
                {
                    static const char* shapes[] = { "Box", "Sphere", "Capsule" };
                    Txt(dl, R13, P(1402, curY + 35), K::Label, "Shape");
                    Dropdown(dl, "##p_col_shape", P(1515, curY + 24), ImVec2(135, 22), shapes, 3, &o->colliderShape);

                    Txt(dl, R13, P(1402, curY + 66), K::Label, "Is Trigger");
                    CheckBox("##p_col_trigger", dl, P(1524, curY + 66), &o->colliderIsTrigger, "Toggle Trigger");

                    float y = curY + 96.0f;
                    if (o->colliderShape == 0)
                    {
                        Txt(dl, R13, P(1402, y), K::Label, "Half Extents");
                        DragCell(dl, "##p_box_x", P(1463 + 0 * 63.0f, y - 11), ImVec2(61, 22), &o->colliderHalfExtents[0], "%.3f", 0.01f, "X", 15, false, 0.001f, 10000.0f);
                        DragCell(dl, "##p_box_y", P(1463 + 1 * 63.0f, y - 11), ImVec2(61, 22), &o->colliderHalfExtents[1], "%.3f", 0.01f, "Y", 15, false, 0.001f, 10000.0f);
                        DragCell(dl, "##p_box_z", P(1463 + 2 * 63.0f, y - 11), ImVec2(61, 22), &o->colliderHalfExtents[2], "%.3f", 0.01f, "Z", 15, false, 0.001f, 10000.0f);
                        y += 34.0f;
                    }
                    else if (o->colliderShape == 1)
                    {
                        Txt(dl, R13, P(1402, y), K::Label, "Radius");
                        DragCell(dl, "##p_sphere_r", P(1515, y - 11), ImVec2(135, 22), &o->colliderRadius, "%.3f", 0.01f, nullptr, 6, true, 0.001f, 10000.0f);
                        y += 34.0f;
                    }
                    else
                    {
                        Txt(dl, R13, P(1402, y), K::Label, "Radius");
                        DragCell(dl, "##p_caps_r", P(1515, y - 11), ImVec2(135, 22), &o->colliderRadius, "%.3f", 0.01f, nullptr, 6, true, 0.001f, 10000.0f);
                        y += 30.0f;
                        Txt(dl, R13, P(1402, y), K::Label, "Half Height");
                        DragCell(dl, "##p_caps_h", P(1515, y - 11), ImVec2(135, 22), &o->colliderCapsuleHalfHeight, "%.3f", 0.01f, nullptr, 6, true, 0.0f, 10000.0f);
                        y += 34.0f;
                    }

                    curY = y + 8.0f;
                }
                else curY += 34.0f;
            }

            // ---- Add Component button ----
            const ImVec2 btnMin = P(1425, curY + 6);
            const ImVec2 btnMax = P(1630, curY + 32);
            ImGui::SetCursorScreenPos(btnMin);
            ImGui::InvisibleButton("##add_comp", ImVec2(btnMax.x - btnMin.x, btnMax.y - btnMin.y));
            const bool btnHov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) ImGui::OpenPopup("##add_comp_popup");
            dl->AddRectFilled(btnMin, btnMax, btnHov ? IM_COL32(42, 48, 70, 255) : IM_COL32(28, 32, 46, 255), 4.0f);
            dl->AddRect(btnMin, btnMax, K::Border, 4.0f);
            const char* addTxt = "+ Add Component";
            Txt(dl, R13, ImVec2((btnMin.x + btnMax.x - TW(R13, addTxt)) * 0.5f, (btnMin.y + btnMax.y) * 0.5f), K::TextHi, addTxt);

            ImGui::SetNextWindowPos(ImVec2(btnMin.x, btnMax.y + 3));
            ImGui::SetNextWindowSize(ImVec2(btnMax.x - btnMin.x, 0));
            if (ImGui::BeginPopup("##add_comp_popup"))
            {
                if (ImGui::MenuItem("Mesh Renderer", nullptr, o->hasMesh, !o->hasMesh))
                {
                    ob::PushUndo(doc, "Add Mesh Renderer");
                    o->hasMesh = true;
                }
                if (ImGui::MenuItem("Light", nullptr, o->hasLight, !o->hasLight))
                {
                    ob::PushUndo(doc, "Add Light");
                    o->hasLight = true;
                }
                if (ImGui::MenuItem("Camera", nullptr, o->hasCamera, !o->hasCamera))
                {
                    ob::PushUndo(doc, "Add Camera");
                    o->hasCamera = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Rigidbody", nullptr, o->hasPhysicsBody, !o->hasPhysicsBody))
                {
                    ob::PushUndo(doc, "Add Rigidbody");
                    o->hasPhysicsBody = true;
                    if (!o->hasCollider) o->hasCollider = true;
                }
                if (ImGui::MenuItem("Box Collider", nullptr, o->hasCollider && o->colliderShape == 0, true))
                {
                    ob::PushUndo(doc, "Add Box Collider");
                    o->hasCollider = true;
                    o->colliderShape = 0;
                }
                if (ImGui::MenuItem("Sphere Collider", nullptr, o->hasCollider && o->colliderShape == 1, true))
                {
                    ob::PushUndo(doc, "Add Sphere Collider");
                    o->hasCollider = true;
                    o->colliderShape = 1;
                    if (o->colliderRadius <= 0.0f) o->colliderRadius = 0.5f;
                }
                if (ImGui::MenuItem("Capsule Collider", nullptr, o->hasCollider && o->colliderShape == 2, true))
                {
                    ob::PushUndo(doc, "Add Capsule Collider");
                    o->hasCollider = true;
                    o->colliderShape = 2;
                    if (o->colliderRadius <= 0.0f) o->colliderRadius = 0.5f;
                    if (o->colliderCapsuleHalfHeight < 0.0f) o->colliderCapsuleHalfHeight = 0.5f;
                }
                ImGui::EndPopup();
            }
            curY += 46.0f;
        }
        else
        {
            Txt(dl, R13, P(1402, 188), K::Dim, "Select a GameObject to edit components.");
            curY = 220.0f;
        }

        // keeps the scroll range tight
        ImGui::SetCursorScreenPos(P(1390, curY + 10.0f));
        ImGui::Dummy(ImVec2(1, 1));
        ImGui::PopClipRect();

        // fixed header (drawn last so scrolled content slides under it)
        dl->AddRectFilled(ImVec2(pos.x + 1, pos.y + 1), ImVec2(pos.x + size.x - 1, pos.y + 28), K::Head, 3.0f, ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(pos.x + 1, pos.y + 27.5f), ImVec2(pos.x + size.x - 1, pos.y + 27.5f), K::Border);
        IcoInfo(dl, ImVec2(pos.x + 12, pos.y + 14), K::Icon);
        Txt(dl, SB14, ImVec2(pos.x + 24, pos.y + 14), K::TextHi, "Inspector");
        IcoX(dl, ImVec2(pos.x + size.x - 14, pos.y + 14), 4.5f, K::Label);
        TipAt(ImVec2(pos.x + 12, pos.y + 14), 9, "Inspector - properties of the selected object");
        TipAt(ImVec2(pos.x + size.x - 14, pos.y + 14), 9, "Close panel");
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Console
// ----------------------------------------------------------------------------
static void DrawConsole(float ey)
{
    if (BeginPanel("##Console", ImVec2(9, 693 + ey), ImVec2(554, 212), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 off(0, ey);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };
        dl->AddRectFilled(P(10, 721), P(562, 904), IM_COL32(15, 17, 24, 255), 3.0f, ImDrawFlags_RoundCornersBottom);

        const float rowH = 26.5f, bodyH = 183.0f;
        const float maxScroll = ImMax(0.0f, g_log.size() * rowH + 8.0f - bodyH);
        if (ImGui::IsWindowHovered()) g_logScroll = ImClamp(g_logScroll - ImGui::GetIO().MouseWheel * rowH, 0.0f, maxScroll);
        g_logScroll = ImClamp(g_logScroll, 0.0f, maxScroll);

        if (g_consoleTab == 0)
        {
            ImGui::PushClipRect(P(10, 722), P(562, 904), true);
            for (size_t i = 0; i < g_log.size(); ++i)
            {
                const float cy = 738.0f + i * rowH - g_logScroll;
                const ImVec2 ic = P(28, cy);
                TipAt(ic, 9, g_log[i].type == 0 ? "Info message" : "Success message");
                if (g_log[i].type == 0)
                {
                    dl->AddCircleFilled(ic, 9.5f, IM_COL32(59, 140, 245, 255), 24);
                    dl->AddLine(ImVec2(ic.x, ic.y - 0.5f), ImVec2(ic.x, ic.y + 4.5f), IM_COL32(255, 255, 255, 255), 2.0f);
                    dl->AddCircleFilled(ImVec2(ic.x, ic.y - 4.0f), 1.4f, IM_COL32(255, 255, 255, 255));
                    const std::string line = "[INFO] " + g_log[i].msg;
                    Txt(dl, R14, P(47, cy), IM_COL32(223, 226, 238, 255), line.c_str());
                }
                else
                {
                    dl->AddCircleFilled(ic, 9.5f, IM_COL32(34, 197, 94, 255), 24);
                    IcoCheck(dl, ic, 4.5f, IM_COL32(255, 255, 255, 255), 2.0f);
                    Txt(dl, R14, P(47, cy), IM_COL32(61, 220, 132, 255), "[SUCCESS]");
                    Txt(dl, R14, P(47 + TW(R14, "[SUCCESS] "), cy), IM_COL32(223, 226, 238, 255), g_log[i].msg.c_str());
                }
            }
            ImGui::PopClipRect();
            IcoX(dl, P(541, 735), 4.5f, K::Label, 1.3f);
            TipAt(P(541, 735), 9, "Close");
            dl->AddRectFilled(P(557, 726), P(560, 900), IM_COL32(34, 39, 55, 255), 2.0f);
        }

        // tab bar (drawn last)
        dl->AddRectFilled(P(10, 694), P(562, 721), K::Head, 3.0f, ImDrawFlags_RoundCornersTop);
        dl->AddLine(P(10, 720.5f), P(562, 720.5f), K::Border);
        struct CT { float x0, x1, icon, text; const char* name; };
        static const CT tabs[4] = { { 9, 97, 24, 36, "Console" },{ 97, 183, 113, 124, "Profiler" },{ 183, 313, 197, 208, "Asset Browser" },{ 313, 420, 320, 328, "Build Output" } };
        for (int i = 0; i < 4; ++i)
        {
            const CT& t = tabs[i];
            const bool on = g_consoleTab == i;
            ImGui::PushID(i);
            ImGui::SetCursorScreenPos(P(t.x0 + 1, 694));
            ImGui::InvisibleButton("ct", ImVec2(t.x1 - t.x0 - 1, 26));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) g_consoleTab = i;
            ImGui::PopID();
            if (on) dl->AddRectFilled(P(t.x0 + 1, 694), P(t.x1, 721), K::TabOn, 4.0f, ImDrawFlags_RoundCornersTop);
            else if (hov) dl->AddRectFilled(P(t.x0 + 1, 694), P(t.x1, 721), K::Hover, 4.0f, ImDrawFlags_RoundCornersTop);
            const ImU32 col = on ? K::TextHi : K::TabOff;
            const ImVec2 ic = P(t.icon, 707);
            if (i == 0) IcoTerm(dl, ic, col); else if (i == 1) IcoBars(dl, ic, col); else if (i == 2) IcoGrid(dl, ic, col); else IcoCube(dl, ic, 7.0f, col, false);
            Txt(dl, R13, P(t.text, 707), col, t.name);
            static const char* const kConsoleTips[4] = { "Console - engine log", "Profiler", "Asset Browser", "Build Output" };
            TipAt(ic, 9, kConsoleTips[i]);
        }
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Project (tab bar + asset tree + preview)
// ----------------------------------------------------------------------------
static void DrawProject(float ex, float ey)
{
    // tab bar
    if (BeginPanel("##ProjectBar", ImVec2(571, 693 + ey), ImVec2(812 + ex, 28), kNoScroll, K::Head))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 off(0, ey);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };
        dl->AddRectFilled(P(572, 694), P(797, 721), K::TabOn, 4.0f, ImDrawFlags_RoundCornersTop);
        IcoGrid(dl, P(586, 707), K::TextHi);
        Txt(dl, R13, P(597, 707), K::TextHi, "Project");
        IcoX(dl, P(784, 707), 4.0f, K::Label, 1.3f);
        IcoX(dl, P(1369 + ex, 707), 4.5f, K::Label, 1.3f);
        TipAt(P(586, 707), 9, "Project - files of this game");
        TipAt(P(784, 707), 8, "Close tab");
        TipAt(P(1369 + ex, 707), 9, "Close panel");
    }
    ImGui::End();

    // asset tree
    static float g_projScroll = 0.0f;
    if (BeginPanel("##ProjectTree", ImVec2(571, 722 + ey), ImVec2(226, 183), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 off(0, ey);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };

        struct ProjRow { int level; std::string name; std::string path; bool file; bool hasKids; bool open; int projIdx; };
        std::vector<ProjRow> projRows;
        int hideLevel = 99;
        for (int i = 0; i < (int)g_proj.size(); ++i)
        {
            PNode& n = g_proj[i];
            if (n.level > hideLevel) continue;
            hideLevel = 99;
            const bool isScenesFolder = (strcmp(n.name, "Scenes") == 0);
            const bool hasKids = isScenesFolder ? !g_projectSceneFiles.empty() : n.hasKids;
            projRows.push_back(ProjRow{ n.level, n.name, "", n.file, hasKids, n.open, i });

            if (isScenesFolder && n.open)
            {
                for (const std::string& p : g_projectSceneFiles)
                {
                    const std::string fn = ob::SceneDisplayNameFromPath(p) + ".scene";
                    projRows.push_back(ProjRow{ 2, fn, p, true, false, false, -1 });
                }
            }
            if (n.hasKids && !n.open) hideLevel = n.level;
        }

        const float rowH = 21.6f;
        const float maxScroll = ImMax(0.0f, (float)projRows.size() * rowH + 8.0f - 183.0f);
        if (ImGui::IsWindowHovered())
            g_projScroll = ImClamp(g_projScroll - ImGui::GetIO().MouseWheel * rowH * 2.0f, 0.0f, maxScroll);
        g_projScroll = ImClamp(g_projScroll, 0.0f, maxScroll);

        dl->PushClipRect(P(572, 723), P(788, 904), true);
        const ob::SceneDocument& curDoc = ActiveScene();
        for (int k = 0; k < (int)projRows.size(); ++k)
        {
            const ProjRow& r = projRows[k];
            const float cy = 738.0f + k * rowH - g_projScroll;
            if (cy < 712.0f || cy > 915.0f) continue;

            float ax = 0, ix, tx;
            if (r.level == 0) { ax = 583; ix = 603; tx = 618; }
            else if (r.level == 1) { ax = 598; ix = 621; tx = 636; }
            else { ix = 639; tx = 653; }

            const bool isCurrentScene = r.file && !curDoc.filePath.empty() && curDoc.filePath == r.path;
            ImGui::PushID(k);
            if (r.hasKids && r.projIdx >= 0)
            {
                ImGui::SetCursorScreenPos(P(ax - 8, cy - 10.8f));
                ImGui::InvisibleButton("arr", ImVec2(16, 21.6f));
                if (ImGui::IsItemClicked()) g_proj[r.projIdx].open = !g_proj[r.projIdx].open;
                IcoChev(dl, P(ax, cy), 4.0f, K::Label, r.open);
                TipAt(P(ax, cy), 9, r.open ? "Collapse" : "Expand");
            }
            ImGui::SetCursorScreenPos(P(572, cy - 10.8f));
            ImGui::InvisibleButton("row", ImVec2(214, 21.6f));
            const bool hov = ImGui::IsItemHovered();
            if (isCurrentScene) dl->AddRectFilled(P(572, cy - 10.8f), P(786, cy + 10.8f), K::Select);
            else if (hov)       dl->AddRectFilled(P(572, cy - 10.8f), P(786, cy + 10.8f), K::Hover);
            if (r.file && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                ActionOpenSceneFromPath(r.path);
            ImGui::PopID();

            if (r.file) IcoFile(dl, P(ix, cy), isCurrentScene ? K::Blue : K::Label);
            else IcoFolder(dl, P(ix, cy), 17.0f, K::Gold);
            TipAt(P(ix, cy), 9, r.file ? "Scene file (double-click to open)" : "Folder");
            Txt(dl, R14, P(tx, cy), isCurrentScene ? K::TextHi : K::Text, r.name.c_str());
        }
        dl->PopClipRect();
        dl->AddRectFilled(P(789, 727), P(792, 900), IM_COL32(34, 39, 55, 255), 2.0f);
    }
    ImGui::End();

    // preview
    if (BeginPanel("##ProjectPreview", ImVec2(803, 722 + ey), ImVec2(502 + ex, 183), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 off(ex * 0.5f, ey);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };
        dl->AddRectFilledMultiColor(ImVec2(804, 723 + ey), ImVec2(1304 + ex, 904 + ey), IM_COL32(15, 15, 28, 255), IM_COL32(13, 14, 24, 255), IM_COL32(10, 11, 18, 255), IM_COL32(12, 12, 22, 255));
        for (int i = 10; i >= 1; --i) dl->AddCircleFilled(P(930, 820), 18.0f + i * 9.0f, IM_COL32(110, 50, 230, 5), 48);
        DrawLogo(dl, P(868, 770), 124, 103, true);

        // "OBLIVION" with glow + vertical gradient
        for (int i = 0; i < 8; ++i)
        {
            const float a = i * 0.785398f;
            TextFit(dl, SB40, 1027 + off.x + cosf(a) * 2.0f, 803 + off.y + sinf(a) * 2.0f, 240, "OBLIVION", IM_COL32(124, 58, 237, 28));
        }
        const int v0 = dl->VtxBuffer.Size;
        TextFit(dl, SB40, 1027 + off.x, 803 + off.y, 240, "OBLIVION", IM_COL32(255, 255, 255, 255));
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, P(0, 782), P(0, 826), IM_COL32(205, 188, 255, 255), IM_COL32(124, 58, 237, 255));

        const ImU32 sub = IM_COL32(195, 200, 220, 255);
        TextFit(dl, R14, 1044 + off.x, 841 + off.y, 46, "BUILD", sub);
        TextFit(dl, R14, 1120 + off.x, 841 + off.y, 61, "CREATE", sub);
        TextFit(dl, R14, 1209 + off.x, 841 + off.y, 41, "PLAY", sub);
        dl->AddCircleFilled(P(1105, 841), 1.9f, sub);
        dl->AddCircleFilled(P(1195, 841), 1.9f, sub);
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Performance
// ----------------------------------------------------------------------------
static const int kN = 48;   // history length = number of points in each graph

// ----------------------------------------------------------------------------
//  Real-time performance monitor (FPS, CPU, GPU)
// ----------------------------------------------------------------------------
// true  = utilisation of the whole CPU and of the whole render GPU (NVIDIA overlay style)
// false = only what this engine process uses
static const bool kSystemWideUsage = true;

// VSync caps the frame rate at the monitor refresh rate (the FPS then looks "stuck" at 60/144).
// While the game is playing it is off, so FPS shows the real speed you are getting;
// while stopped the editor uses VSync so it stays idle and cool.
static const bool kVSyncWhilePlaying = false;
static const bool kVSyncWhenStopped = true;

struct PerfMonitor
{
    float fps[kN] = {};     // raw history: frames per second
    float cpu[kN] = {};     // raw history: CPU %
    float gpu[kN] = {};     // raw history: GPU %

    void Init()
    {
        QueryPerformanceFrequency(&m_freq);
        m_cores = (double)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        if (m_cores < 1.0) m_cores = 1.0;
        m_pid = GetCurrentProcessId();
        SampleCpu();        // baseline, so the first displayed value is a real delta
    }

    void Shutdown() { CloseGpu(); }

    // Tell the monitor which GPU the engine renders on, so only that GPU is measured
    // (the NVIDIA card on a laptop with integrated + discrete graphics).
    void SetGpuAdapter(const LUID& luid)
    {
        wchar_t t[64];
        swprintf(t, 64, L"luid_0x%08x_0x%08x", (unsigned)luid.HighPart, (unsigned)luid.LowPart);
        m_luidTag = t;
    }

    // Call once per frame with the frame time in seconds.
    void Update(float dt)
    {
        m_uptime += dt;
        m_accTime += dt;
        ++m_accFrames;
        if (m_accTime < kInterval) return;

        const float f = (float)((double)m_accFrames / m_accTime);
        m_accTime = 0.0;
        m_accFrames = 0;

        // The GPU counters are opened after the first second, once our process owns GPU engines.
        if (!m_gpuTried && m_uptime > 1.0) { OpenGpu(); m_gpuTried = true; }

        Push(fps, f);
        Push(cpu, SampleCpu());
        Push(gpu, SampleGpu());
        if (m_samples < kN) ++m_samples;

        const int n = ImMin(4, m_samples);          // numbers = average of the last second
        g_stats.fps = Avg(fps, n);
        g_stats.cpu = Avg(cpu, n);
        g_stats.gpu = Avg(gpu, n);
        g_stats.ms = g_stats.fps > 0.0f ? 1000.0f / g_stats.fps : 0.0f;
    }

private:
    static constexpr double kInterval = 0.25;       // seconds per sample

    double         m_uptime = 0.0, m_accTime = 0.0;
    int            m_accFrames = 0, m_samples = 0;
    // CPU
    LARGE_INTEGER  m_freq = {};
    double         m_cores = 1.0;
    DWORD          m_pid = 0;
    bool           m_haveCpu = false;
    ULONGLONG      m_lastIdle = 0, m_lastTotal = 0, m_lastProc = 0, m_lastWall = 0;
    // GPU (Windows "GPU Engine" performance counters, any vendor, Windows 10 1709+)
    PDH_HQUERY     m_gpuQuery = nullptr;
    PDH_HCOUNTER   m_gpuCounter = nullptr;
    std::vector<BYTE> m_gpuBuf;
    std::wstring   m_luidTag;      // e.g. "luid_0x00000000_0x0000e3f4" (lower case)
    int            m_gpuMiss = 0;
    bool           m_gpuTried = false;

    static ULONGLONG U64(const FILETIME& ft)
    {
        ULARGE_INTEGER u;
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        return u.QuadPart;
    }
    static void Push(float* a, float v) { for (int i = 0; i < kN - 1; ++i) a[i] = a[i + 1]; a[kN - 1] = v; }
    static float Avg(const float* a, int n)
    {
        if (n < 1) return 0.0f;
        float s = 0.0f;
        for (int i = kN - n; i < kN; ++i) s += a[i];
        return s / (float)n;
    }

    float SampleCpu()
    {
        float r = 0.0f;
        if (kSystemWideUsage)
        {
            FILETIME fi, fk, fu;
            if (!GetSystemTimes(&fi, &fk, &fu)) return 0.0f;
            const ULONGLONG idle = U64(fi), total = U64(fk) + U64(fu);      // kernel time already includes idle time
            if (m_haveCpu)
            {
                const double dTotal = (double)(total - m_lastTotal), dIdle = (double)(idle - m_lastIdle);
                if (dTotal > 0.0) r = (float)((dTotal - dIdle) / dTotal * 100.0);
            }
            m_lastIdle = idle;
            m_lastTotal = total;
        }
        else
        {
            FILETIME ct, et, fk, fu;
            if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &fk, &fu)) return 0.0f;
            LARGE_INTEGER q;
            QueryPerformanceCounter(&q);
            const ULONGLONG proc = U64(fk) + U64(fu);                       // 100 ns units
            const ULONGLONG wall = (ULONGLONG)((double)q.QuadPart * 1e7 / (double)m_freq.QuadPart);
            if (m_haveCpu)
            {
                const double dWall = (double)(wall - m_lastWall), dProc = (double)(proc - m_lastProc);
                if (dWall > 0.0) r = (float)(dProc / (dWall * m_cores) * 100.0);   // 100% = all cores busy
            }
            m_lastProc = proc;
            m_lastWall = wall;
        }
        m_haveCpu = true;
        return ImClamp(r, 0.0f, 100.0f);
    }

    void OpenGpu()
    {
        if (PdhOpenQueryW(nullptr, 0, &m_gpuQuery) != ERROR_SUCCESS) { m_gpuQuery = nullptr; return; }
        if (PdhAddEnglishCounterW(m_gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &m_gpuCounter) != ERROR_SUCCESS)
        {
            PdhCloseQuery(m_gpuQuery);      // Windows/driver without GPU engine counters
            m_gpuQuery = nullptr;
            m_gpuCounter = nullptr;
            return;
        }
        PdhCollectQueryData(m_gpuQuery);    // first sample: rate counters need two
    }

    void CloseGpu()
    {
        if (m_gpuQuery) PdhCloseQuery(m_gpuQuery);
        m_gpuQuery = nullptr;
        m_gpuCounter = nullptr;
    }

    float SampleGpu()
    {
        if (!m_gpuQuery) return 0.0f;
        if (PdhCollectQueryData(m_gpuQuery) != ERROR_SUCCESS) return 0.0f;

        DWORD size = 0, count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(m_gpuCounter, PDH_FMT_DOUBLE, &size, &count, nullptr);
        for (int tries = 0; st == PDH_MORE_DATA && tries < 3; ++tries)
        {
            m_gpuBuf.resize(size);
            st = PdhGetFormattedCounterArrayW(m_gpuCounter, PDH_FMT_DOUBLE, &size, &count, (PPDH_FMT_COUNTERVALUE_ITEM_W)m_gpuBuf.data());
        }
        if (st != ERROR_SUCCESS) return 0.0f;

        // Instance names look like  pid_1234_luid_0x..._phys_0_eng_0_engtype_3D
        // Sum the processes per engine, then take the busiest engine (this is what Task Manager reports).
        const PDH_FMT_COUNTERVALUE_ITEM_W* it = (const PDH_FMT_COUNTERVALUE_ITEM_W*)m_gpuBuf.data();
        wchar_t pidTagRaw[32];
        swprintf(pidTagRaw, 32, L"pid_%lu_", (unsigned long)m_pid);
        const std::wstring pidTag(pidTagRaw);

        std::map<std::wstring, double> engines;
        bool found = false;
        for (DWORD i = 0; i < count; ++i)
        {
            const DWORD cs = it[i].FmtValue.CStatus;
            if (cs != PDH_CSTATUS_VALID_DATA && cs != PDH_CSTATUS_NEW_DATA) continue;
            if (!it[i].szName) continue;
            std::wstring nm(it[i].szName);
            for (wchar_t& ch : nm) ch = (wchar_t)towlower(ch);
            // only the GPU the engine renders on (ignores the integrated GPU)
            if (!m_luidTag.empty() && nm.find(m_luidTag) == std::wstring::npos) continue;
            // optional: only this process
            if (!kSystemWideUsage && nm.compare(0, pidTag.size(), pidTag) != 0) continue;
            const size_t k = nm.find(L"_luid_");
            engines[k == std::wstring::npos ? nm : nm.substr(k)] += it[i].FmtValue.doubleValue;
            found = true;
        }

        if (!found)
        {
            if (++m_gpuMiss >= 12) { m_gpuMiss = 0; CloseGpu(); OpenGpu(); }   // re-enumerate instances
            return 0.0f;
        }
        m_gpuMiss = 0;

        double best = 0.0;
        for (const auto& kv : engines) if (kv.second > best) best = kv.second;
        return (float)ImClamp(best, 0.0, 100.0);
    }
};
static PerfMonitor g_perf;

static void Graph(ImDrawList* dl, ImVec2 tl, ImVec2 br, const float* v, ImU32 col)
{
    ImVec2 pts[kN];
    const float w = br.x - tl.x, h = br.y - tl.y;
    for (int i = 0; i < kN; ++i) pts[i] = ImVec2(tl.x + w * i / (float)(kN - 1), br.y - v[i] * h);
    const ImDrawListFlags old = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    const ImU32 fill = (col & 0x00FFFFFF) | (38u << 24);
    for (int i = 0; i < kN - 1; ++i)
        dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, br.y), ImVec2(pts[i].x, br.y), fill);
    dl->Flags = old;
    dl->AddPolyline(pts, kN, col, ImDrawFlags_None, 1.5f);
}

static void DrawPerformance(float ex, float ey)
{
    if (BeginPanel("##Performance", ImVec2(1311 + ex, 722 + ey), ImVec2(354, 183), kNoScroll, K::Panel))
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 off(ex, ey);
        auto P = [&](float x, float y) { return ImVec2(x + off.x, y + off.y); };
        dl->AddRectFilled(P(1312, 723), P(1664, 746), K::Head, 3.0f, ImDrawFlags_RoundCornersTop);
        dl->AddLine(P(1312, 745.5f), P(1664, 745.5f), K::Border);
        IcoBars(dl, P(1322, 734), K::Icon);
        TipAt(P(1322, 734), 9, "Performance - live FPS, CPU and GPU");
        Txt(dl, SB135, P(1331, 734), K::TextHi, "Performance");
        IcoX(dl, P(1651, 734), 4.5f, K::Label);
        TipAt(P(1651, 734), 9, "Close panel");

        char b[32];
        Txt(dl, SB15, P(1321, 763), K::TextHi, "FPS");
        snprintf(b, sizeof(b), "%.0f", g_stats.fps);
        Txt(dl, SB30, P(1321, 790), K::Green, b);
        Txt(dl, R14, P(1321, 818), K::Text, "CPU");
        snprintf(b, sizeof(b), "%.0f%%", g_stats.cpu);
        Txt(dl, SB25, P(1321, 841), IM_COL32(45, 156, 255, 255), b);
        Txt(dl, R14, P(1321, 865), K::Text, "GPU");
        snprintf(b, sizeof(b), "%.0f%%", g_stats.gpu);
        Txt(dl, SB25, P(1321, 886), IM_COL32(208, 43, 208, 255), b);

        // Real history: FPS auto-scales (minimum 60), CPU and GPU use a fixed 0-100 % scale.
        float v[kN], peak = 60.0f;
        for (int i = 0; i < kN; ++i) peak = ImMax(peak, g_perf.fps[i]);
        peak *= 1.1f;
        for (int i = 0; i < kN; ++i) v[i] = ImClamp(g_perf.fps[i] / peak, 0.0f, 1.0f);
        Graph(dl, P(1405, 765), P(1652, 807), v, K::Green);
        for (int i = 0; i < kN; ++i) v[i] = ImClamp(g_perf.cpu[i] / 100.0f, 0.0f, 1.0f);
        Graph(dl, P(1405, 820), P(1652, 862), v, IM_COL32(45, 156, 255, 255));
        for (int i = 0; i < kN; ++i) v[i] = ImClamp(g_perf.gpu[i] / 100.0f, 0.0f, 1.0f);
        Graph(dl, P(1405, 868), P(1652, 892), v, IM_COL32(192, 38, 211, 255));
    }
    ImGui::End();
}

// ----------------------------------------------------------------------------
//  Whole editor
// ----------------------------------------------------------------------------
static void DrawEditor(ImVec2 disp)
{
    const float ex = disp.x - 1672.0f;   // extra width  vs the reference
    const float ey = disp.y - 941.0f;    // extra height vs the reference
    ImGuiIO& io = ImGui::GetIO();
    g_perf.Update(io.DeltaTime);

    if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) g_showStats = !g_showStats;                  // render statistics
    // F4 is global to the editor but must not fire while an editor text field
    // or inline rename is consuming keyboard input.
    if (!io.WantTextInput && g_editId == 0 && g_renamingId == 0 &&
        ImGui::IsKeyPressed(ImGuiKey_F4, false))
    {
        OutputDebugStringA("OBLIVION F4 key detected by editor input.\n");
        Benchmark4KStart(); // deterministic 4K asset benchmark (toggle start/cancel)
    }
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F9, false))
        RequestEnvironmentReview();
    if (ImGui::IsKeyPressed(ImGuiKey_F7, false))
        g_renderer.SetHLODEnabled(!g_renderer.HLODEnabled()); // Stage 4 HLOD debug toggle
    if (ImGui::IsKeyPressed(ImGuiKey_F8, false))
        g_renderer.SetImportedInstancingEnabled(!g_renderer.ImportedInstancingEnabled()); // Imported-mesh instancing toggle

    // File shortcuts
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
    {
        if (io.KeyShift) ActionSaveSceneAs();
        else ActionSaveScene();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) ActionOpenSceneDialog();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) ActionNewScene();

    // Edit & Tool shortcuts (disabled while typing or flying)
    if (!io.WantTextInput && g_editId == 0 && g_renamingId == 0)
    {
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
        {
            if (io.KeyShift) ActionRedo();
            else ActionUndo();
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) ActionRedo();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) ActionDuplicate();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) ActionCopy();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false)) ActionCut();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) ActionPaste();
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) ActionDelete();

        if (!g_gameView &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
            !g_editorCamera.IsLooking())
        {
            if (ImGui::IsKeyPressed(ImGuiKey_W, false)) g_transformTool = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) g_transformTool = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_R, false)) g_transformTool = 2;
        }
    }

    DrawTopBar(disp, ex);
    DrawHierarchy(ey);
    DrawViewport(ex, ey);
    DrawInspector(ex, ey);
    DrawConsole(ey);
    DrawProject(ex, ey);
    DrawPerformance(ex, ey);
    ShowTooltip();
}

// ----------------------------------------------------------------------------
//  Win32 + D3D11 boilerplate
// ----------------------------------------------------------------------------
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static IDXGISwapChain* g_pSwapChain = nullptr;
static bool                    g_SwapChainOccluded = false;
static UINT                    g_ResizeWidth = 0, g_ResizeHeight = 0;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

static void CreateRenderTarget()
{
    ID3D11Texture2D* pBackBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
}
static void CleanupRenderTarget()
{
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}
static bool CreateDeviceD3D(HWND hWnd)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT flags = 0;

#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_FEATURE_LEVEL featureLevel;

    const D3D_FEATURE_LEVEL featureLevelArray[] =
    {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0
    };

    DXGI_ADAPTER_DESC1 selectedAdapterDesc = {};
    IDXGIAdapter1* selectedAdapter = ob::gpu::PickMainHardwareAdapter(&selectedAdapterDesc);
    if (!selectedAdapter)
    {
        OutputDebugStringA("OBLIVION: no hardware GPU adapter found.\n");
        return false;
    }

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        selectedAdapter,
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        featureLevelArray,
        ARRAYSIZE(featureLevelArray),
        D3D11_SDK_VERSION,
        &sd,
        &g_pSwapChain,
        &g_pd3dDevice,
        &featureLevel,
        &g_pd3dDeviceContext
    );
    selectedAdapter->Release();

    if (FAILED(hr))
    {
        char error[192] = {};
        sprintf_s(error, "OBLIVION: D3D11 creation failed on selected GPU (0x%08X).\n", (unsigned)hr);
        OutputDebugStringA(error);
        return false;
    }

    CreateRenderTarget();

    return true;
}

// LUID + name of the GPU the device really runs on (used to measure that GPU).
static bool GetRenderAdapterLuid(LUID* luid, wchar_t* name, size_t nameCap)
{
    IDXGIDevice* dev = nullptr;
    if (!g_pd3dDevice || FAILED(g_pd3dDevice->QueryInterface(IID_PPV_ARGS(&dev)))) return false;
    bool ok = false;
    IDXGIAdapter* ad = nullptr;
    if (SUCCEEDED(dev->GetAdapter(&ad)) && ad)
    {
        DXGI_ADAPTER_DESC d;
        if (SUCCEEDED(ad->GetDesc(&d)))
        {
            *luid = d.AdapterLuid;
            wcsncpy_s(name, nameCap, d.Description, _TRUNCATE);
            ok = true;
        }
        ad->Release();
    }
    dev->Release();
    return ok;
}

static void CleanupDeviceD3D()
{
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release();        g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release();        g_pd3dDevice = nullptr; }
}

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_NCCALCSIZE:                     // remove the native frame: we draw our own title bar
        if (wParam == TRUE)
        {
            if (IsZoomed(hWnd))
            {
                NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*)lParam;
                const int fx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                const int fy = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                p->rgrc[0].left += fx; p->rgrc[0].right -= fx; p->rgrc[0].top += fy; p->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST:                      // resize borders for the frameless window
    {
        if (!IsZoomed(hWnd))
        {
            const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            RECT rc; GetWindowRect(hWnd, &rc);
            const int b = 6;
            const bool L = pt.x < rc.left + b, R = pt.x >= rc.right - b, T = pt.y < rc.top + b, B = pt.y >= rc.bottom - b;
            if (T && L) return HTTOPLEFT;
            if (T && R) return HTTOPRIGHT;
            if (B && L) return HTBOTTOMLEFT;
            if (B && R) return HTBOTTOMRIGHT;
            if (L) return HTLEFT;
            if (R) return HTRIGHT;
            if (T) return HTTOP;
            if (B) return HTBOTTOM;
        }
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO:
    {
        MINMAXINFO* mm = (MINMAXINFO*)lParam;
        mm->ptMinTrackSize.x = 1400;
        mm->ptMinTrackSize.y = 700;
        return 0;
    }
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_DPICHANGED:
    {
        // Per-monitor v2: the window may have moved to a differently-scaled monitor.
        RECT* prc = (RECT*)lParam;
        SetWindowPos(hWnd, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top, SWP_NOZORDER);
        g_uiDpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(hWnd);
        if (ImGui::GetCurrentContext() != nullptr)
            LoadAllFonts();   // ClearFonts + re-bake every size at the new DPI scale
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int main(int argc, char** argv)
{
    // Visual Studio, Explorer and test runners can start the editor with different
    // working directories. Resolve the project asset root before opening assets.
    {
        namespace fs = std::filesystem;
        const fs::path manifest = fs::path(L"Assets") / L"StressTest" / L"Manifests" / L"stress_runtime_manifest_v2.json";
        std::error_code ec;
        if (!fs::is_regular_file(manifest, ec))
        {
            wchar_t modulePath[32768] = {};
            const DWORD length = GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
            if (length > 0 && length < std::size(modulePath))
            {
                fs::path parent = fs::path(modulePath).parent_path();
                for (int depth = 0; depth < 8 && !parent.empty(); ++depth)
                {
                    bool found = false;
                    for (const fs::path& candidate : { parent, parent / L"OblivionEngine" })
                    {
                        ec.clear();
                        if (fs::is_regular_file(candidate / manifest, ec))
                        {
                            ec.clear();
                            fs::current_path(candidate, ec);
                            found = !ec;
                            if (found) break;
                        }
                    }
                    if (found || parent == parent.parent_path()) break;
                    parent = parent.parent_path();
                }
            }
        }
    }
    bool autoBench4k = false;
    bool environmentReview = false;
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i] && std::strcmp(argv[i], "--auto-bench4k") == 0)
            autoBench4k = true;
        if (argv[i] && std::strcmp(argv[i], "--environment-review") == 0)
            environmentReview = autoBench4k = true;
    }
    ImGui_ImplWin32_EnableDpiAwareness();

    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, GetModuleHandle(nullptr), nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"OblivionEditor", nullptr };
    RegisterClassExW(&wc);

    RECT wa;
    SystemParametersInfo(SPI_GETWORKAREA, 0, &wa, 0);
    const int ww = ImMin(1672, (int)(wa.right - wa.left)), wh = ImMin(941, (int)(wa.bottom - wa.top));
    const int wx = wa.left + ((wa.right - wa.left) - ww) / 2, wy = wa.top + ((wa.bottom - wa.top) - wh) / 2;
    g_hwnd = CreateWindowW(wc.lpszClassName, L"OBLIVION", WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        wx, wy, ww, wh, nullptr, nullptr, wc.hInstance, nullptr);
    SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    if (!CreateDeviceD3D(g_hwnd))
    {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    g_perf.Init();

    {
        LUID luid = {};
        wchar_t gpuName[128] = L"";

        if (GetRenderAdapterLuid(&luid, gpuName, 128))
        {
            g_perf.SetGpuAdapter(luid);

            const int gpuNameBytes = WideCharToMultiByte(
                CP_UTF8, 0, gpuName, -1, nullptr, 0, nullptr, nullptr);
            if (gpuNameBytes > 1)
            {
                std::string gpuNameUtf8(static_cast<size_t>(gpuNameBytes), '\0');
                WideCharToMultiByte(CP_UTF8, 0, gpuName, -1,
                    gpuNameUtf8.data(), gpuNameBytes, nullptr, nullptr);
                gpuNameUtf8.resize(static_cast<size_t>(gpuNameBytes - 1));
                LogInfo("D3D11 renderer GPU: " + gpuNameUtf8);
            }

            wchar_t msg[220];
            swprintf(msg, 220, L"OBLIVION renders on: %s\n", gpuName);
            OutputDebugStringW(msg);
        }
    }
    const bool rendererStarted =
        g_renderer.Init(g_pd3dDevice, g_pd3dDeviceContext);

    char debugMessage[512] = {};

    sprintf_s(
        debugMessage,
        "OBLIVION: Init result=%d | Ready=%d | Error=%s\n",
        rendererStarted ? 1 : 0,
        g_renderer.Ready() ? 1 : 0,
        g_renderer.Error().c_str()
    );
    OutputDebugStringA(debugMessage);

    // Never enter the editor loop with a partially initialized renderer. In
    // Debug builds D3D11's validation layer raises an exception when Render
    // tries to map a missing constant buffer, which obscures the real startup
    // error and terminates the process with 0x87D.
    if (!rendererStarted || !g_renderer.Ready())
    {
        g_renderer.Shutdown();
        g_perf.Shutdown();
        CleanupDeviceD3D();
        if (g_hwnd && IsWindow(g_hwnd))
        {
            DestroyWindow(g_hwnd);
            g_hwnd = nullptr;
        }
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 2;
    }

    ShowWindow(g_hwnd, environmentReview ? SW_SHOWNOACTIVATE : SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    SetupStyle();
    g_uiDpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(g_hwnd);
    LoadAllFonts();

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // Optional automated smoke path (real editor binary): starts F4 benchmark after startup.
    bool autoBench4kPending = autoBench4k;
    int autoBench4kStartupFrames = 0;

    // ------------------------------------------------------------------------
    // Main editor loop
    // ------------------------------------------------------------------------
    MSG msg = {};
    using Clock = std::chrono::high_resolution_clock;
    auto msSince = [](const Clock::time_point& a, const Clock::time_point& b) -> float
    {
        return std::chrono::duration<float, std::milli>(b - a).count();
    };

    while (msg.message != WM_QUIT)
    {
        const auto frameStart = Clock::now();
        // Process Windows messages.
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);

            if (msg.message == WM_QUIT)
                break;
        }
        const auto afterMsg = Clock::now();

        if (msg.message == WM_QUIT)
            break;

        UpdateOpenWorldBuild();
        if (autoBench4kPending)
        {
            ++autoBench4kStartupFrames;
            if (autoBench4kStartupFrames > 180 && g_renderer.Ready() && !Benchmark4KActive() && g_bench4k.phase == Benchmark4KState::Phase::Idle)
            {
                Benchmark4KStart();
                autoBench4kPending = false;
            }
        }

        // Keep normal editor use idle while minimized/occluded. The explicit
        // --auto-bench4k smoke path must continue rendering its offscreen scene
        // and advancing F4 without taking focus or showing a foreground window.
        if (g_SwapChainOccluded && !autoBench4k)
        {
            const HRESULT testResult =
                g_pSwapChain->Present(0, DXGI_PRESENT_TEST);

            if (testResult == DXGI_STATUS_OCCLUDED)
            {
                Sleep(10);
                continue;
            }

            if (FAILED(testResult))
                break;

            g_SwapChainOccluded = false;
        }

        // Handle window resizing.
        if (g_ResizeWidth != 0 && g_ResizeHeight != 0)
        {
            CleanupRenderTarget();

            const HRESULT resizeResult = g_pSwapChain->ResizeBuffers(
                0,
                g_ResizeWidth,
                g_ResizeHeight,
                DXGI_FORMAT_UNKNOWN,
                0
            );

            g_ResizeWidth = 0;
            g_ResizeHeight = 0;

            if (FAILED(resizeResult))
            {
                OutputDebugStringA(
                    "OBLIVION: Swap-chain resize failed.\n"
                );
                break;
            }

            CreateRenderTarget();
        }
        const auto afterUpdate = Clock::now();

        // Start the ImGui frame before any editor widgets are submitted.
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        const auto afterImGuiNewFrame = Clock::now();

        // ---- Render the scene to the off-screen viewport texture ----
        // Resize the renderer off-screen resources first so this frame
        // renders at the current viewport panel size.
        if (g_vpW > 0 && g_vpH > 0 && (g_vpW != g_renderer.Width() || g_vpH != g_renderer.Height()))
            g_renderer.Resize(g_vpW, g_vpH);

        // Build view from the editor camera
        const ob::View view = g_cam.ToView(60.0f, 0.1f, 6000.0f);

        ob::SceneDocument& sceneDoc = ActiveScene();

        // Play-mode physics simulation (fixed-step accumulator). Step before
        // building render/light snapshots so this frame reflects the latest
        // physics-transformed scene state.
        if (g_playing && !g_paused)
        {
            if (!g_physicsRuntimeValid)
            {
                g_physicsRuntimeValid = g_physicsRuntime.BuildFromScene(sceneDoc);
                if (!g_physicsRuntimeValid)
                    LogInfo(std::string("Physics runtime rebuild failed: ") + g_physicsRuntime.LastError());
            }
            if (g_physicsRuntimeValid)
            {
                const double dt = std::clamp(static_cast<double>(io.DeltaTime), 0.0, 0.1);
                g_physicsFixedAccumulatorUi += dt;
                // Prevent spiral of death; keep a bounded budget per frame.
                int steps = 0;
                while (g_physicsFixedAccumulatorUi >= (1.0 / 60.0) && steps < 4)
                {
                    if (!g_physicsRuntime.Step(sceneDoc, 1.0 / 60.0))
                    {
                        LogInfo(std::string("Physics step failed: ") + g_physicsRuntime.LastError());
                        g_physicsRuntimeValid = false;
                        break;
                    }
                    g_physicsFixedAccumulatorUi -= (1.0 / 60.0);
                    ++steps;
                }
                if (steps == 4 && g_physicsFixedAccumulatorUi > (1.0 / 60.0))
                    g_physicsFixedAccumulatorUi = std::fmod(g_physicsFixedAccumulatorUi, (1.0 / 60.0));
            }
        }

        const ob::SceneDocument& scene = sceneDoc;

        // Build light from the active scene's directional light (default if none)
        ob::SceneLight light;
        for (const auto& obj : scene.objs)
        {
            if (obj.hasLight && obj.lightType == 0)
            {
                light.dirToSun = ob::Normalize(ob::Vec3(obj.pos[0], obj.pos[1], obj.pos[2]));
                light.color = ob::Vec3(obj.lightColor[0], obj.lightColor[1], obj.lightColor[2]);
                light.intensity = obj.intensity;
                break;
            }
        }

        Benchmark4KTick();
        const bool benchActive = Benchmark4KActive();
        const bool persistentLandscapeFrame = !benchActive &&
            g_bench4k.landscapeVisible && g_renderer.WorldEnabled();
        if (persistentLandscapeFrame)
        {
            // Keep the completed F4 landscape visible if the user toggles the
            // streamed world off and back on after the benchmark.
            g_renderer.SetWorldVegetationEnabled(false);
            g_renderer.SetSceneObjectsInWorldMode(true);
        }

        // Build object array from scene objects that have a mesh
        std::vector<ob::SceneObject> objs;
        if (!benchActive && !persistentLandscapeFrame)
        {
            for (const auto& o : scene.objs)
            {
                if (o.hasMesh)
                {
                    ob::SceneObject so;
                    so.world = ob::GetWorldMatrix(scene, o.id);
                    if (!ob::TryGetWorldPosition(scene, o.id, so.worldPosition))
                        continue;
                    so.hasWorldPosition = true;
                    so.color = ob::Vec3(o.meshColor[0], o.meshColor[1], o.meshColor[2]);
                    so.opacity = o.meshOpacity;
                    so.alphaCutoff = o.alphaCutoff;
                    so.meshIndex = o.meshIdx;
                    so.meshAssetPath = o.meshAssetPath;
                    {
                        ob::Renderer::MaterialPaths mp;
                        mp.albedo = o.materialTexturePath;
                        mp.normal = o.materialNormalPath;
                        mp.roughness = o.materialRoughnessPath;
                        mp.metallic = o.materialMetallicPath;
                        mp.ao = o.materialAOPath;
                        mp.emissive = o.materialEmissivePath;
                        mp.opacity = o.materialOpacityPath;
                        mp.roughnessFactor = o.materialRoughness;
                        mp.metallicFactor = o.materialMetallic;
                        mp.aoStrength = o.materialAO;
                        mp.normalScale = o.materialNormalScale;
                        mp.emissiveFactor = o.materialEmissive;
                        so.matId = g_renderer.ResolvePBRMaterial(mp);
                        if (so.matId < 0) so.matId = 0;
                    }
                    so.cast = o.cast;
                    so.recv = o.recv;
                    objs.push_back(so);
                }
            }
        }

        // Preload any imported mesh assets referenced by scene objects outside Renderer::Render().
        // LoadMeshAsset() is cached and marks failures, so this does not repeat disk I/O for
        // already-loaded or already-failed paths.
        if (!benchActive && !persistentLandscapeFrame && !objs.empty())
            g_renderer.PreloadSceneMeshes(objs.data(), static_cast<int>(objs.size()));

        const auto beforeRender = Clock::now();
        if (benchActive)
        {
            // Benchmark owns the render loop for deterministic case progression.
            // (Benchmark4KTick() rendered the active case frame this tick.)
        }
        else if (persistentLandscapeFrame)
        {
            g_renderer.Render(view, light,
                g_bench4k.activeRenderObjects.empty() ? nullptr : g_bench4k.activeRenderObjects.data(),
                static_cast<int>(g_bench4k.activeRenderObjects.size()), io.DeltaTime);
        }
        else
        {
            g_renderer.Render(view, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), io.DeltaTime);
        }
        if (!benchActive) UpdateEnvironmentReviewCapture();
        // Opt-in editor smoke test using the same framing and capture as F9.
        if (environmentReview && !benchActive)
        {
            if (g_reviewCaptureFailed || g_bench4k.phase == Benchmark4KState::Phase::Failed ||
                g_bench4k.phase == Benchmark4KState::Phase::Cancelled || g_reviewCaptures >= 10)
                PostQuitMessage(0);
            else if (g_bench4k.phase == Benchmark4KState::Phase::Completed &&
                g_reviewPendingFrames == 0)
                RequestEnvironmentReview();
        }
        const auto afterRender = Clock::now();

        // ---------------------------------------------------------

        // Draw all editor panels.
        DrawEditor(ImGui::GetIO().DisplaySize);
        const auto afterEditorUi = Clock::now();

        // Finish ImGui rendering.
        ImGui::Render();

        // Render the editor onto the swap-chain back buffer.
        const float clearColor[4] =
        {
            0.035f,
            0.040f,
            0.060f,
            1.0f
        };

        g_pd3dDeviceContext->OMSetRenderTargets(
            1,
            &g_mainRenderTargetView,
            nullptr
        );

        g_pd3dDeviceContext->ClearRenderTargetView(
            g_mainRenderTargetView,
            clearColor
        );

        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const auto afterImGuiRender = Clock::now();

        // VSync policy.
        const UINT syncInterval =
            g_gameView
            ? (kVSyncWhilePlaying ? 1U : 0U)
            : (kVSyncWhenStopped ? 1U : 0U);

        const HRESULT presentResult =
            g_pSwapChain->Present(syncInterval, 0);
        const auto afterPresent = Clock::now();
        g_frameTiming.msgMs = msSince(frameStart, afterMsg);
        g_frameTiming.updateMs = msSince(afterMsg, afterUpdate);
        g_frameTiming.imguiNewFrameMs = msSince(afterUpdate, afterImGuiNewFrame);
        g_frameTiming.scenePrepMs = msSince(afterImGuiNewFrame, beforeRender);
        g_frameTiming.rendererMs = msSince(beforeRender, afterRender);
        g_frameTiming.editorUiMs = msSince(afterRender, afterEditorUi);
        g_frameTiming.imguiRenderMs = msSince(afterEditorUi, afterImGuiRender);
        g_frameTiming.presentMs = msSince(afterImGuiRender, afterPresent);
        g_frameTiming.totalMs = msSince(frameStart, afterPresent);

        if (presentResult == DXGI_STATUS_OCCLUDED)
        {
            g_SwapChainOccluded = true;
        }
        else if (FAILED(presentResult))
        {
            OutputDebugStringA(
                "OBLIVION: Swap-chain Present failed.\n"
            );
            break;
        }
    }

    // ------------------------------------------------------------------------
    // Shutdown
    // ------------------------------------------------------------------------

    if (Benchmark4KActive())
        Benchmark4KStop(true, "Cancelled during editor shutdown");
    if (g_benchmark4kMeshWorker.joinable())
        g_benchmark4kMeshWorker.join();

    JoinOpenWorldBuild();
    g_renderer.Shutdown();
    g_perf.Shutdown();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();

    if (g_hwnd && IsWindow(g_hwnd))
    {
        DestroyWindow(g_hwnd);
        g_hwnd = nullptr;
    }

    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return 0;
}







