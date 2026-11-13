#include "upscale.h"

#include <windowsx.h>
#include <intrin.h>

#include "MinHook.h"
#include "common.h"

namespace srw {

UpscaleWindow g_up;

namespace {

BOOL(WINAPI* g_origGetCursorPos)(LPPOINT) = nullptr;
BOOL(WINAPI* g_origSetCursorPos)(int, int) = nullptr;
BOOL(WINAPI* g_origClipCursor)(const RECT*) = nullptr;
BOOL(WINAPI* g_origGetClientRect)(HWND, LPRECT) = nullptr;
BOOL(WINAPI* g_origGetWindowRect)(HWND, LPRECT) = nullptr;
BOOL(WINAPI* g_origScreenToClient)(HWND, LPPOINT) = nullptr;
UINT(WINAPI* g_origGetRawInputData)(HRAWINPUT, UINT, LPVOID, PUINT, UINT) = nullptr;
BOOL(WINAPI* g_origGetCursorInfo)(PCURSORINFO) = nullptr;
DWORD(WINAPI* g_origGetMessagePos)(void) = nullptr;
BOOL(WINAPI* g_origGetPhysicalCursorPos)(LPPOINT) = nullptr;
BOOL(WINAPI* g_origClientToScreen)(HWND, LPPOINT) = nullptr;

// Runs on the window's own thread (posted from the render thread, so nothing can deadlock).
void FitWindow(HWND h)
{
    RECT mr;
    if (!MonitorRectOf(h, &mr) || IsIconic(h)) return;
    LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE);
    LONG_PTR want = (st & ~(LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_DLGFRAME | WS_BORDER)) | WS_POPUP;
    if (want != st) SetWindowLongPtrW(h, GWL_STYLE, want);
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    LONG_PTR wantEx = ex & ~(LONG_PTR)(WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE | WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE);
    if (wantEx != ex) SetWindowLongPtrW(h, GWL_EXSTYLE, wantEx);
    SetWindowPos(h, HWND_TOP, mr.left, mr.top, mr.right - mr.left, mr.bottom - mr.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    Log("upscale: window %p fitted to the monitor (%ld,%ld %ldx%ld)", (void*)h, mr.left, mr.top, mr.right - mr.left, mr.bottom - mr.top);
}

// The game window's client area as the calling thread sees it: origin on the desktop and size.
// Never the render thread's numbers for another thread - with DPI virtualization they differ.
bool ClientSpace(POINT* org, SIZE* size)
{
    HWND h = g_up.hwnd;
    RECT cr = {};
    POINT o = { 0, 0 };
    if (!h || !GetClientRect(h, &cr) || cr.right <= 0 || cr.bottom <= 0 || !ClientToScreen(h, &o)) return false;
    *org = o;
    size->cx = cr.right; size->cy = cr.bottom;
    return true;
}

LRESULT CALLBACK UpscaleWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (g_up.fitMsg && m == g_up.fitMsg) { FitWindow(h); return 0; }
    if (g_cfg.diagInput) {
        static volatile LONG nMove = 0, nBtn = 0, nRaw = 0;
        static volatile LONG nSpace = 0;
        if ((m == WM_LBUTTONDOWN || m == WM_MOUSEMOVE) && InterlockedIncrement(&nSpace) <= 2) {
            Log("diag: mouse message 0x%04x raw lParam %d,%d", m, GET_X_LPARAM(l), GET_Y_LPARAM(l));
            DiagSpace("window procedure", h);
        }
        if (m == WM_MOUSEMOVE) { if ((w & MK_LBUTTON) || DiagTick(&nMove)) Log("diag: WM_MOUSEMOVE %d,%d%s", GET_X_LPARAM(l), GET_Y_LPARAM(l), (w & MK_LBUTTON) ? " (drag)" : ""); }
        else if (m >= WM_LBUTTONDOWN && m <= WM_MBUTTONDBLCLK) { InterlockedIncrement(&nBtn); Log("diag: mouse button msg 0x%04x at %d,%d", m, GET_X_LPARAM(l), GET_Y_LPARAM(l)); }
        else if (m == WM_INPUT) { if (DiagTick(&nRaw)) Log("diag: WM_INPUT"); }
        else if (m == WM_SIZE) Log("diag: WM_SIZE type %u %dx%d", (unsigned)w, LOWORD(l), HIWORD(l));
        else if (m == WM_ACTIVATEAPP || m == WM_ACTIVATE) Log("diag: %s wParam %u", m == WM_ACTIVATE ? "WM_ACTIVATE" : "WM_ACTIVATEAPP", (unsigned)w);
    }
    if (g_up.active && g_up.gw > 0 && (MouseMode() & 1)) {
        POINT org; SIZE cs;
        if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && ClientSpace(&org, &cs)) {
            int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
            if (m == WM_MOUSEWHEEL || m == WM_MOUSEHWHEEL) { x -= org.x; y -= org.y; }   // these carry screen coordinates
            l = MAKELPARAM((short)(x * g_up.gw / cs.cx), (short)(y * g_up.gh / cs.cy));
        } else if (m == WM_SIZE && w != SIZE_MINIMIZED) {
            l = MAKELPARAM(g_up.gw, g_up.gh);   // the game keeps seeing its own resolution
        }
    }
    return g_up.unicode ? CallWindowProcW(g_up.oldProc, h, m, w, l) : CallWindowProcA(g_up.oldProc, h, m, w, l);
}

BOOL WINAPI Hook_GetCursorPos(LPPOINT p)
{
    BOOL r = g_origGetCursorPos(p);
    static volatile LONG nDiag = 0;
    if (r && p && DiagTick(&nDiag)) Log("diag: GetCursorPos %ld,%ld from %s", p->x, p->y, ModuleOf(_ReturnAddress()).c_str());
    POINT org; SIZE cs;
    if (r && p && g_up.active && g_up.gw > 0 && (MouseMode() & 2) && ClientSpace(&org, &cs)) {
        p->x = (p->x - org.x) * g_up.gw / cs.cx;
        p->y = (p->y - org.y) * g_up.gh / cs.cy;
    }
    return r;
}

BOOL WINAPI Hook_SetCursorPos(int x, int y)
{
    static volatile LONG nDiag = 0;
    if (DiagTick(&nDiag)) Log("diag: SetCursorPos %d,%d from %s", x, y, ModuleOf(_ReturnAddress()).c_str());
    POINT org; SIZE cs;
    if (g_up.active && g_up.gw > 0 && g_up.gh > 0 && (MouseMode() & 2) && ClientSpace(&org, &cs)) {
        x = org.x + x * cs.cx / g_up.gw;
        y = org.y + y * cs.cy / g_up.gh;
    }
    return g_origSetCursorPos(x, y);
}

BOOL WINAPI Hook_ClipCursor(const RECT* rc)
{
    static volatile LONG nDiag = 0;
    static volatile LONG nSpace = 0;
    if (g_cfg.diagInput && g_up.active && InterlockedIncrement(&nSpace) <= 1) DiagSpace("game code calling ClipCursor", g_up.hwnd);
    if (DiagTick(&nDiag)) {
        if (rc) Log("diag: ClipCursor %ld,%ld-%ld,%ld from %s", rc->left, rc->top, rc->right, rc->bottom, ModuleOf(_ReturnAddress()).c_str());
        else Log("diag: ClipCursor(null) from %s", ModuleOf(_ReturnAddress()).c_str());
    }
    POINT org; SIZE cs;
    if (rc && g_up.active && g_up.gw > 0 && g_up.gh > 0 && (MouseMode() & 2) && ClientSpace(&org, &cs)) {
        RECT s = { org.x + rc->left * cs.cx / g_up.gw,  org.y + rc->top * cs.cy / g_up.gh,
                   org.x + rc->right * cs.cx / g_up.gw, org.y + rc->bottom * cs.cy / g_up.gh };
        return g_origClipCursor(&s);
    }
    return g_origClipCursor(rc);
}

// diag_input only: who asks for the window size / converts coordinates / reads raw input
BOOL WINAPI Hook_GetClientRect(HWND h, LPRECT r)
{
    BOOL ok = g_origGetClientRect(h, r);
    static volatile LONG n = 0;
    if (ok && r && h == g_up.hwnd && !AddrInModule(_ReturnAddress(), g_self) && DiagTick(&n))
        Log("diag: GetClientRect %ldx%ld from %s", r->right, r->bottom, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

BOOL WINAPI Hook_GetWindowRect(HWND h, LPRECT r)
{
    BOOL ok = g_origGetWindowRect(h, r);
    static volatile LONG n = 0;
    if (ok && r && h == g_up.hwnd && !AddrInModule(_ReturnAddress(), g_self) && DiagTick(&n))
        Log("diag: GetWindowRect %ld,%ld-%ld,%ld from %s", r->left, r->top, r->right, r->bottom, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

BOOL WINAPI Hook_ScreenToClient(HWND h, LPPOINT p)
{
    POINT in = p ? *p : POINT{};
    BOOL ok = g_origScreenToClient(h, p);
    static volatile LONG n = 0;
    if (ok && p && DiagTick(&n))
        Log("diag: ScreenToClient(%p) %ld,%ld -> %ld,%ld from %s", (void*)h, in.x, in.y, p->x, p->y, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

UINT WINAPI Hook_GetRawInputData(HRAWINPUT a, UINT b, LPVOID c, PUINT d, UINT e)
{
    static volatile LONG n = 0;
    if (DiagTick(&n)) Log("diag: GetRawInputData from %s", ModuleOf(_ReturnAddress()).c_str());
    return g_origGetRawInputData(a, b, c, d, e);
}

BOOL WINAPI Hook_GetCursorInfo(PCURSORINFO ci)
{
    BOOL ok = g_origGetCursorInfo(ci);
    static volatile LONG n = 0;
    if (ok && ci && !AddrInModule(_ReturnAddress(), g_self) && DiagTick(&n))
        Log("diag: GetCursorInfo %ld,%ld from %s", ci->ptScreenPos.x, ci->ptScreenPos.y, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

DWORD WINAPI Hook_GetMessagePos(void)
{
    DWORD v = g_origGetMessagePos();
    static volatile LONG n = 0;
    if (DiagTick(&n)) Log("diag: GetMessagePos %d,%d from %s", GET_X_LPARAM(v), GET_Y_LPARAM(v), ModuleOf(_ReturnAddress()).c_str());
    return v;
}

BOOL WINAPI Hook_GetPhysicalCursorPos(LPPOINT p)
{
    BOOL ok = g_origGetPhysicalCursorPos(p);
    static volatile LONG n = 0;
    if (ok && p && DiagTick(&n)) Log("diag: GetPhysicalCursorPos %ld,%ld from %s", p->x, p->y, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

BOOL WINAPI Hook_ClientToScreen(HWND h, LPPOINT p)
{
    POINT in = p ? *p : POINT{};
    BOOL ok = g_origClientToScreen(h, p);
    static volatile LONG n = 0;
    if (ok && p && !AddrInModule(_ReturnAddress(), g_self) && DiagTick(&n))
        Log("diag: ClientToScreen %ld,%ld -> %ld,%ld from %s", in.x, in.y, p->x, p->y, ModuleOf(_ReturnAddress()).c_str());
    return ok;
}

void HookUser32(HMODULE u32, const char* name, void* detour, void** orig)
{
    void* target = (void*)GetProcAddress(u32, name);
    if (!target) { Log("%s: not found - not hooked", name); return; }
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    Log("hook %s @ %p (%s): %s", name, target, ModuleOf(target).c_str(), MH_StatusToString(st));
}

}   // namespace

int MouseMode()
{
    static const int mode = [] {
        int m = g_cfg.upscaleMouse;
        if (m < 0) {
            const bool tridef = GetModuleHandleW(L"TriDefD3D9.dll") || GetModuleHandleW(L"TriDefIgnition.dll")
                                || GetModuleHandleW(L"TriDefIgnition64.dll") || GetModuleHandleW(L"TriDefDXGI64.dll")
                                || GetModuleHandleW(L"TriDefD3D1164.dll");
            m = tridef ? 0 : 3;
            Log("upscale: mouse scaling %s", tridef ? "off - under TriDef 3D the cursor is already in the game's resolution"
                                                    : "on (window messages and cursor API)");
        } else {
            Log("upscale: mouse scaling mode %d (SRWeave.ini)", m);
        }
        return m;
    }();
    return mode;
}

bool MonitorRectOf(HWND hwnd, RECT* out)
{
    MONITORINFO mi = { sizeof mi };
    HMONITOR m = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    if (!m || !GetMonitorInfoW(m, &mi)) return false;
    *out = mi.rcMonitor;
    return true;
}

bool MonitorPixels(HWND hwnd, UINT* pw, UINT* ph, RECT* seen)
{
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof mi;
    HMONITOR m = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    if (!m || !GetMonitorInfoW(m, &mi)) return false;
    if (seen) *seen = mi.rcMonitor;
    DEVMODEW dm = {};
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth && dm.dmPelsHeight) {
        *pw = dm.dmPelsWidth; *ph = dm.dmPelsHeight;
    } else {
        *pw = (UINT)(mi.rcMonitor.right - mi.rcMonitor.left); *ph = (UINT)(mi.rcMonitor.bottom - mi.rcMonitor.top);
    }
    return true;
}

// diag_input: what coordinate space the calling thread is in
void DiagSpace(const char* where, HWND h)
{
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    auto pCtx = (void*(WINAPI*)())GetProcAddress(u32, "GetThreadDpiAwarenessContext");
    auto pWinCtx = (void*(WINAPI*)(HWND))GetProcAddress(u32, "GetWindowDpiAwarenessContext");
    auto pAw = (int(WINAPI*)(void*))GetProcAddress(u32, "GetAwarenessFromDpiAwarenessContext");
    auto pWinDpi = (UINT(WINAPI*)(HWND))GetProcAddress(u32, "GetDpiForWindow");
    auto pSysDpi = (UINT(WINAPI*)())GetProcAddress(u32, "GetDpiForSystem");
    auto pPhys = (BOOL(WINAPI*)(LPPOINT))GetProcAddress(u32, "GetPhysicalCursorPos");
    const int aw = (pCtx && pAw) ? pAw(pCtx()) : -9;
    const int waw = (pWinCtx && pAw) ? pAw(pWinCtx(h)) : -9;
    RECT cr = {}, wr = {}, mr = {};
    GetClientRect(h, &cr); GetWindowRect(h, &wr);
    UINT pw = 0, ph = 0;
    MonitorPixels(h, &pw, &ph, &mr);
    POINT cp = {}, pp = {};
    if (g_origGetCursorPos) g_origGetCursorPos(&cp); else GetCursorPos(&cp);
    if (pPhys) pPhys(&pp);
    Log("diag: space at %s: awareness thread %d window %d (0 unaware, 1 system, 2 per-monitor), dpi window %u system %u, "
        "client %ldx%ld, window %ld,%ld-%ld,%ld, monitor seen %ldx%ld real %ux%u, cursor %ld,%ld physical %ld,%ld",
        where, aw, waw, pWinDpi ? pWinDpi(h) : 0, pSysDpi ? pSysDpi() : 0, cr.right, cr.bottom, wr.left, wr.top, wr.right, wr.bottom,
        mr.right - mr.left, mr.bottom - mr.top, pw, ph, cp.x, cp.y, pp.x, pp.y);
}

// diag_input: the first calls of each kind, then one in 400
bool DiagTick(volatile LONG* n)
{
    if (!g_cfg.diagInput) return false;
    LONG c = InterlockedIncrement(n);
    return c <= 6 || c % 400 == 0;
}

void EnsureUpscaleWindow(HWND hwnd, const RECT& mr, UINT gw, UINT gh)
{
    if (!g_up.fitMsg) g_up.fitMsg = RegisterWindowMessageW(L"SRWeaveUpscaleFit");
    if (g_up.procHwnd != hwnd) {
        g_up.unicode = IsWindowUnicode(hwnd) != FALSE;
        g_up.oldProc = (WNDPROC)(g_up.unicode ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)UpscaleWndProc)
                                              : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)UpscaleWndProc));
        g_up.procHwnd = hwnd;
        Log("upscale: window %p subclassed (%s)", (void*)hwnd, g_up.unicode ? "unicode" : "ansi");
    }
    g_up.gw = (int)gw; g_up.gh = (int)gh;
    RECT wr = {};
    if (GetWindowRect(hwnd, &wr) && !EqualRect(&wr, &mr) && !IsIconic(hwnd)) {
        ULONGLONG now = GetTickCount64();
        if (now - g_up.lastFit > 500) { g_up.lastFit = now; PostMessageW(hwnd, g_up.fitMsg, 0, 0); }
    }
}

void InstallInputHooks()
{
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32 || !((MouseMode() & 2) || g_cfg.diagInput)) return;
    HookUser32(u32, "GetCursorPos", (void*)&Hook_GetCursorPos, (void**)&g_origGetCursorPos);
    HookUser32(u32, "SetCursorPos", (void*)&Hook_SetCursorPos, (void**)&g_origSetCursorPos);
    HookUser32(u32, "ClipCursor", (void*)&Hook_ClipCursor, (void**)&g_origClipCursor);
    if (g_cfg.diagInput) {
        HookUser32(u32, "GetClientRect", (void*)&Hook_GetClientRect, (void**)&g_origGetClientRect);
        HookUser32(u32, "GetWindowRect", (void*)&Hook_GetWindowRect, (void**)&g_origGetWindowRect);
        HookUser32(u32, "ScreenToClient", (void*)&Hook_ScreenToClient, (void**)&g_origScreenToClient);
        HookUser32(u32, "GetRawInputData", (void*)&Hook_GetRawInputData, (void**)&g_origGetRawInputData);
        HookUser32(u32, "GetCursorInfo", (void*)&Hook_GetCursorInfo, (void**)&g_origGetCursorInfo);
        HookUser32(u32, "GetMessagePos", (void*)&Hook_GetMessagePos, (void**)&g_origGetMessagePos);
        HookUser32(u32, "GetPhysicalCursorPos", (void*)&Hook_GetPhysicalCursorPos, (void**)&g_origGetPhysicalCursorPos);
        HookUser32(u32, "ClientToScreen", (void*)&Hook_ClientToScreen, (void**)&g_origClientToScreen);
    }
}

}   // namespace srw
