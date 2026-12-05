# DX9 weaving upscale (SRWeaveDX9): development log

**English** · [한국어](dx9-upscale-devlog.ko.md)

Developed and tested on 2026-11-13 on a Helios3D (4K SR panel, Windows display scale 200 %).

- Code: `srweave/src/dx9.cpp` in this repository (commit `bf53644`); settings in `srweave/src/common.h` / `common.cpp`;
  description in `srweave/README.md` / `README.ko.md`.
- Shipped in: tridef3d-win11-injector v3.4.0, and Geo Gaming Hub from 0.1.2 as `Packages\TriDef\sr\x86\SRWeaveDX9.dll`.

## What it solves

SRWeaveDX9 weaves the side-by-side (SBS) picture that TriDef 3D draws, inside the game process, right before Present, with the SR
SDK. It used to **weave into the game's back buffer**, so a game running below the panel's resolution (3840x2160) had its woven
picture stretched by the display scaler. The lenticular pattern has to sit 1:1 on the panel's pixels, so the 3D came out blurred or
broken.

The goal: the game renders at a lower resolution (1080p / 1440p, where text is readable) and **the weave happens at the panel's
resolution**. It does on the TriDef path what geo-11's `upscaling` does.

## How it works

1. **The device is made windowed.** `IDirect3D9::CreateDevice` (vtable slot 16) and `IDirect3DDevice9::Reset` are inline-hooked
   with MinHook: the real `d3d9.dll` functions underneath TriDef's wrapper. When the game asks for fullscreen and its back buffer is
   smaller than the monitor, they are passed on with `Windowed = TRUE` and `FullScreen_RefreshRateInHz = 0`. The game gets its own
   values back (CopyBack), so the game and TriDef still see fullscreen at the game's resolution. If the windowed create fails, it is
   retried with the original values.
2. **The weave goes into a panel-sized swap chain.** At Present, the game's back buffer (TriDef's SBS) is copied with `StretchRect`
   into an SBS texture (resolving MSAA too) and handed to `IDX9Weaver1::setInputViewTexture(tex, width/2, height, fmt, srgb)`. Then
   `weave()` renders into the back buffer of a monitor-sized swap chain made with `CreateAdditionalSwapChain`
   (`D3DSWAPEFFECT_DISCARD`), and that swap chain is presented. The game's own Present is not called. With weaving off
   (Ctrl+Alt+W) the picture is stretched with a linear `StretchRect` instead.
3. **The game window covers the monitor.** The game window is subclassed and made a borderless `WS_POPUP` the size of the monitor.
   `SetWindowPos` is never called from the render thread: a registered message is posted (`PostMessage`) and handled on the window's
   thread, which avoids a deadlock. `WM_SIZE` going to the game is rewritten to the game's resolution.
4. **The game's state is kept.** A `D3DSBT_ALL` state block plus render target, depth and viewport are saved before the weave and
   restored after it. On Reset, `invalidateDeviceObjects` / `restoreDeviceObjects` are called and the additional swap chain is
   recreated.

## Problems met and what came of them

### The mouse (took the longest)

- **Symptom:** menu clicks did nothing, and dragging the model in character creation flickered between two angles.
- **Measured:** the game confines the cursor to its own resolution with `ClipCursor` (e.g. 0,0-2560,1440), and TriDef answers the
  game's `GetClientRect` / `GetWindowRect` with the game's resolution. So **the real cursor position already is in game
  coordinates**. The pointer on screen is drawn by the game into its picture and is upscaled with it.
- **Cause:** the first version scaled window messages and the cursor API from monitor to game coordinates: **scaling twice**. On top
  of that, TriDef's fake window size sometimes reached our own `GetClientRect` and sometimes did not, so while dragging the
  coordinates jumped between two values. That was the flicker.
- **Result:** under TriDef (`TriDefD3D9.dll` or `TriDefIgnition.dll` loaded) the mouse is left alone (`upscale_mouse=auto`). Without
  TriDef, messages and the cursor API are scaled, but that path is not tested yet.

### Other causes of flicker

- **Frame rate:** the device, once windowed, ran without vsync at 130-480 fps. The upscale swap chain is created with
  `D3DPRESENT_INTERVAL_ONE` (`upscale_vsync=1`); measured, it then holds 60 fps.
- **Other Presents:** when the game presents to another swap chain or another window (a character side view and the like), that is
  not the screen picture and is left alone.

### DPI

- **Problem:** in a process that is not DPI-aware, Windows stretches the window's picture by the display scale and the weave misses
  the panel's pixels.
- **Handling:** the DLL makes the process DPI-aware when it loads (`upscale_dpi=1`): `SetProcessDpiAwarenessContext` with
  per-monitor v2, then per-monitor, and `SetProcessDPIAware` if both fail. A process that is already aware is left alone.
- **Check:** `MonitorPixels` compares `EnumDisplaySettings` (real pixels) with `GetMonitorInfo` (the size the calling thread sees).
  If they differ, the window is taken as virtualized, nothing is upscaled, and the log says so.
- **Dragon Age:** the user had put `HIGHDPIAWARE` into the exe's compatibility settings, so it was per-monitor aware already
  (log: "per-monitor already").

### Traps in the test tools

- `SetCursorPos` from a process that is not DPI-aware (PowerShell, for one) scales the coordinates by 200 %; the cursor then sticks
  in the corner of the game's `ClipCursor` (2559,1439) and it looks like "clicks don't work". Automated tests must switch the thread
  with `SetThreadDpiAwarenessContext(PER_MONITOR_AWARE_V2)` and move the cursor **in game coordinates as they are**.
- Running an automated test while the user is using the mouse in the same game mixes the clicks (told apart by the button message
  coordinates in the log).

## Settings (`SRWeave.ini`, `[SRWeave]`)

| Key | Default | Meaning |
|---|---|---|
| `upscale` | 1 | Weave a DX9 game running below the panel's resolution at the panel's resolution. Does nothing when the game already runs at the panel's resolution |
| `upscale_mouse` | auto | auto = nothing under TriDef, both otherwise. `0` nothing, `1` window messages, `2` cursor API, `3` both |
| `upscale_dpi` | 1 | Make the process DPI-aware at load |
| `upscale_vsync` | 1 | `1` vsync, `0` immediate, `-1` the game's swap chain value |
| `diag_input` | 0 | Diagnostic log: DPI per thread, window/monitor size and cursor (DiagSpace), callers of the cursor API, button message coordinates, frame brightness while the left button is held |

## Test results

Tested with Dragon Age: Origins (GOG, 32-bit DX9, TriDef 3D, `HIGHDPIAWARE`).

- **1440p:** the menu's "New game" went through on the first click; dragging the character for 167 frames showed not one jumping
  frame. The user confirmed it by eye as well.
- **1080p:** confirmed by the user.
- **3840x2160 (the panel's resolution):** not upscaled; woven into the game's back buffer as before.

Log example:

```
DPI awareness: per-monitor already
upscale: mouse scaling off - under TriDef 3D the cursor is already in the game's resolution
upscale: CreateDevice fullscreen 2560x1440 @60Hz -> windowed (monitor 3840x2160)
upscale: swap chain 3840x2160 fmt 21 interval 0x1 (game's 0x0, swap effect 1, 1 back buffers) for window ... (game renders 2560x1440)
first upscaled frame: 2560x1440 -> 3840x2160 (weaved)
```

## Not done yet / to look at next (as of 2026-11-13)

- **Without TriDef:** mouse scaling when used as a `d3d9.dll` proxy is not tested.
- **Ex devices:** `PresentEx` / `ResetEx` of `IDirect3DDevice9Ex` are not hooked (as before).
- **DX11:** when this was written, `SRWeaveDX11` had no upscaling; the geo-11 path uses geo-11's own `upscaling`. A DX11 upscale was
  made later but is not in this repository yet: it has not been checked in a game.
- **Window switching:** Alt+Tab, minimising and multiple monitors during upscaling only get the default behaviour.

## Related

- SR SDK header: `sr\weaver\dx9weaver.h` (`CreateDX9Weaver`, `IDX9Weaver1::setInputViewTexture`, `weave`,
  `invalidateDeviceObjects`, `restoreDeviceObjects`). The SDK itself may not be redistributed and is not in this repository.
- The weave has to land 1:1 on the panel's pixels, the process has to be DPI-aware, and the SR runtime is delay-loaded.
