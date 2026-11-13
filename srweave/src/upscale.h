// Window and mouse side of `upscale`, shared by SRWeaveDX9 and SRWeaveDX11: a game that runs
// below the panel's resolution is presented at the panel's resolution into its own window, which
// is made borderless over the whole monitor. See dx9.cpp / dx11.cpp for the graphics side.
#pragma once
#include <windows.h>

namespace srw {

struct UpscaleWindow {
    volatile bool forced = false;   // a fullscreen request was turned into a windowed one underneath the game
    volatile bool active = false;   // frames are going out at the monitor's resolution
    HWND hwnd = nullptr;            // the game window
    int gw = 0, gh = 0;             // the game's resolution
    WNDPROC oldProc = nullptr;
    HWND procHwnd = nullptr;
    bool unicode = false;
    UINT fitMsg = 0;
    ULONGLONG lastFit = 0;
};
extern UpscaleWindow g_up;

// What is scaled back to the game's resolution: bit 0 = mouse messages and WM_SIZE, bit 1 = the
// cursor API. upscale_mouse=auto: nothing under TriDef 3D, both otherwise (see dx9.cpp).
int MouseMode();
bool MonitorRectOf(HWND hwnd, RECT* out);
// The monitor's size in real pixels, and (seen) the same monitor as the calling thread sees it.
// They differ when Windows DPI-virtualizes the caller (an unaware process on a scaled display).
bool MonitorPixels(HWND hwnd, UINT* pw, UINT* ph, RECT* seen);
// diag_input helpers
void DiagSpace(const char* where, HWND h);
bool DiagTick(volatile LONG* n);
// Subclasses the game window (mouse scaling, fitting) and keeps it over the whole monitor. The
// move itself is posted to the window's own thread. Call from the render thread every frame.
void EnsureUpscaleWindow(HWND hwnd, const RECT& mr, UINT gw, UINT gh);
// The user32 hooks upscale_mouse / diag_input need. Between MH_Initialize and MH_EnableHook.
void InstallInputHooks();

}   // namespace srw
