# SRWeave — weaving with the SR SDK directly inside DX9/DX11 games

**English** · [한국어](README.ko.md)

Takes a game image that is already side-by-side (SBS) and weaves it for a lenticular panel with the SR (Simulated Reality / Acer SpatialLabs)
runtime, **inside the game process, right before `Present`**. It does not matter what made the SBS image — TriDef 3D, Geo-11/3DMigoto and ReShade SuperDepth3D all work.
It is one frame faster than capturing the screen and weaving that ([SRCapture3D](https://github.com/nautymac/SRCapture3D)),
and exclusive fullscreen still works.

Requirements: a lenticular 3D panel with the SR/SpatialLabs runtime installed and SR Service running.

| File | Target | Hook points |
|---|---|---|
| `SRWeaveDX9.dll` (x86/x64) | DirectX 9 | `IDirect3DDevice9::Present` / `Reset`, `IDirect3DSwapChain9::Present`; with `upscale` also `IDirect3D9::CreateDevice` |
| `SRWeaveDX11.dll` (x86/x64) | DirectX 11 | `IDXGISwapChain::Present` / `Present1` / `ResizeBuffers`; with `upscale` also `GetBuffer` / `GetDesc` / `GetDesc1` / `GetFullscreenDesc` / `SetFullscreenState` / `GetFullscreenState` / `ResizeTarget` and `IDXGIFactory::CreateSwapChain` / `IDXGIFactory2::CreateSwapChainForHwnd` |

Build output goes to `bin\x64\` and `bin\x86\`. Use the x86 DLL for a 32-bit game and the x64 DLL for a 64-bit game.

## How to use

**A. Injection (default)** — `Tridef3D_Play_SR.exe` (or `Tridef3D_Play.exe --sr`) from [tridef3d-win11-injector](https://github.com/nautymac/tridef3d-win11-injector)
injects this DLL after the TriDef DLLs, in order.
Put `sr\x86\SRWeaveDX9.dll`, `sr\x64\SRWeaveDX11.dll` and so on in the launcher folder. 32-bit game → DX9 DLL, 64-bit → DX11 DLL.

**B. Proxy (file copy)** — Copy `SRWeaveDX9.dll` into the game folder as `d3d9.dll`, or `SRWeaveDX11.dll` as `dxgi.dll` (or `d3d11.dll`).
When the game loads it, it passes calls on to the original in System32 and installs its hooks. Inject TriDef as usual.

## Settings and log

`SRWeave.ini` next to the DLL (`[SRWeave]` section). The log is `SRWeave.log` in the same folder.

| Key | Default | Meaning |
|---|---|---|
| `weave` | 1 | Turns weaving itself on or off |
| `swap_eyes` | 0 | Set to 1 when TriDef outputs the eyes in right\|left order |
| `srgb` | 0 | Treat the back buffer as sRGB |
| `test` | 0 | Left red / right blue instead of the game image (to check weaving and eye order) |
| `lens` | 1 | Turn the lenticular lens on while weaving |
| `latency_frames` | 1 | `setLatencyInFrames` |
| `hook_delay_ms` | 0 | Delays the moment the hooks are installed in injection mode |
| `upscale` | 1 | A game running fullscreen below the panel's resolution is weaved at the panel's resolution. Without it a 1440p game on a 4K panel is weaved at 1440p and stretched by the display, which breaks the lens pattern. Does nothing when the game already runs at the panel's resolution. **DX9:** the device is made windowed underneath the game (which still sees fullscreen at its own resolution), the window is made borderless over the monitor, and each frame is weaved into an additional swap chain of the monitor's size. **DX11:** the game's own swap chain is made windowed with buffers of the monitor's size, the game renders into a back buffer of its own size that it gets from `GetBuffer`, and that is weaved into the real buffer at `Present` (see [DX11 upscale](#dx11-upscale)) — built, not yet tried on a game that runs fullscreen below the panel's resolution. The process is made DPI-aware at load for this; if Windows still DPI-virtualizes the game window, the frame is left alone and the log says so. `0` = off. |
| `upscale_mouse` | auto | With `upscale`: what is scaled back to the game's resolution. `auto` = nothing under TriDef 3D (the game clips the cursor to its own resolution and the pointer is drawn into the picture, so the cursor is in the game's coordinates already; scaling it again breaks clicks — measured with DX9, assumed for DX11), window messages + cursor API otherwise. `0` nothing, `1` messages, `2` cursor API, `3` both. The non-TriDef path is untested. |
| `upscale_dpi` | 1 | With `upscale`: make the process DPI-aware at load if it is not (most old games are not). Windows otherwise stretches the game window's picture by the display scale and the weave misses the panel's pixels. `0` = leave it; a DPI-virtualized game is then not upscaled. |
| `upscale_vsync` | 1 | With `upscale`: `1` present on the vertical blank, `0` at once, `-1` whatever the game's swap chain has. The windowed device underneath otherwise runs unthrottled (hundreds of fps). DX11: a `Present` with sync interval 0 gets 1 (and loses `ALLOW_TEARING`). |
| `diag_input` | 0 | With `upscale`: log how the game reads the mouse and its window size, and the frame brightness while the left button is held. |

How the DX9 upscale was built, the mouse / flicker / DPI problems on the way and the test results:
[docs/dx9-upscale-devlog.md](docs/dx9-upscale-devlog.md).

Hotkeys (game window focused): Ctrl+Alt+W weaving, Ctrl+Alt+S swap left/right, Ctrl+Alt+T test pattern, Ctrl+Alt+L lens.

## How it gets underneath TriDef (the key part)

TriDef hooks even the device creation inside `d3d9.dll` and returns **every device as a complete wrapper object** (the whole vtable is in
`TriDefD3D9.dll`). It also replaces **the vtable pointer of the real device object with a heap copy** and patches only `Present`/`Reset` in it
to point to its own functions. So:

1. Create a temporary device (a wrapper). In the members of its swap chain wrapper, find the **real swap chain**, whose vtable is inside `d3d9.dll`.
2. Get the **real device** with the real swap chain's `GetDevice()` (its vtable is the heap copy).
3. Use the unpatched entries in that copy as a fingerprint to find the original vtable in the original `d3d9.dll` image on disk,
   and get the original `Present`/`Reset` addresses from there (`CleanVtableEntryByFingerprint`).
4. **Inline-hook those real functions with MinHook**. When the TriDef wrapper has finished drawing the SBS image and calls the original, we weave inside that call.

The temporary objects are not released — releasing the TriDef wrapper destabilized TriDef and the game crashed.
`IDirect3DDevice9Ex::PresentEx` is not hooked yet (creating an Ex device also gets it wrapped, and that is unstable).

Weaving steps (DX9): back buffer → `StretchRect` → SBS texture, `setInputViewTexture(tex, width/2, height, format)`,
capture a state block → RT = back buffer, no depth, Z off → `BeginScene`/`weave()`/`EndScene` → restore state → original `Present`.
`invalidateDeviceObjects`/`restoreDeviceObjects` before and after `Reset`.

**Finding the DXGI functions (DX11).** In order: (1) offsets into `dxgi.dll` cached in `%TEMP%\SRWeaveDX11-dxgi-<arch>.txt`, keyed by
`dxgi.dll`'s time stamp and size, so after the first game nothing has to be created; (2) a temporary device + swap chain whose TriDef wrapper
holds the real swap chain in a member (as above; the result is written to the cache); (3) as a last resort `rundll32 SRWeaveDX11.dll,ProbeDxgi`,
which makes a swap chain in a process of its own and writes where its methods sit inside `dxgi.dll` (TriDef can follow the game into that
child process too, in which case it finds nothing). Steam's overlay patches `Present`/`Present1`/`ResizeBuffers`/`SetFullscreenState`/
`CreateSwapChain`/`CreateSwapChainForHwnd` before we get there; MinHook chains on top of it, and the log says where such a function already jumped.

## DX11 upscale

DXGI has no additional swap chains like DX9, and a flip-model window takes only one swap chain, so the game's own swap chain is changed
underneath it (hooks on the real `dxgi.dll` functions, below TriDef's wrapper):

- `CreateSwapChain` / `CreateSwapChainForHwnd` asking for exclusive fullscreen below the monitor's resolution, or `SetFullscreenState(TRUE)`
  on such a swap chain, give a **windowed swap chain with buffers of the monitor's size** (real pixels); the window is made borderless over the
  monitor as in DX9.
- The game and TriDef get a **proxy back buffer** of the size they asked for from `GetBuffer`. `GetDesc` / `GetDesc1` / `GetFullscreenDesc` /
  `GetFullscreenState` report what they asked for (fullscreen, their size and refresh rate). `ResizeBuffers` resizes the proxy and keeps the
  real buffers at the monitor's size; `ResizeTarget` does not move the window; `SetFullscreenState(FALSE)` ends it at the next `ResizeBuffers`.
- At `Present` the SBS picture in the proxy is copied (MSAA resolved) and weaved into the real back buffer at the monitor's size. With weaving off
  (Ctrl+Alt+W) it is stretched there with a linear filter instead.
- Calls coming from `dxgi.dll` and `d3d11.dll` themselves always see the real swap chain.
- If the swap chain was made before the hooks were in, nothing changes until the game calls `SetFullscreenState(TRUE)` or `ResizeBuffers`.

Not covered: a game in a borderless window that renders below the monitor's resolution (its buffers are smaller than the window and DXGI
stretches them) — that is not a fullscreen request, so it is weaved at its own resolution as before.

## Build

```
powershell -ExecutionPolicy Bypass -File setup-deps.ps1 -SrSdkInstaller <win64.exe> -SrSdk32Installer <win32.exe>
powershell -ExecutionPolicy Bypass -File build.ps1
```

All you need is MSVC (x86 and x64 cross tools) and the Windows 10 SDK. `build.ps1` finds MSVC and the SDK by itself and builds both architectures
with Ninja (if it can't find them, set `$env:SRWEAVE_MSVC` and `$env:SRWEAVE_SDK`). The CRT is linked statically, the SR runtime DLLs are
delay-loaded (they are looked up in the SpatialLabs install folder), and MinHook (BSD-2) is included in `third_party\minhook`.

The SR SDK is not redistributed — `setup-deps.ps1` unpacks it from a LeiaSR/SpatialLabs runtime installer. To build the x86 DLL
you also need the win32 SDK. It is inside the `temp\` folder you get when you unpack the win64 installer.

## Verification (2026-09-23)

Left 4 Dead (DX9, 32-bit) + TriDef 3D: hooks on the real `d3d9.dll` functions, SR context and weaver created, `first weaved frame`,
two in-game resolution changes (`Reset`) passed, the game kept running.

Binary Domain (DX9, 32-bit) + TriDef 3D: `GetSwapChain(0)` on the temporary device wrapper failed with `0x8876086c` (D3DERR_INVALIDCALL),
so at first not a single hook was installed. A fallback path was added — instead of going through the swap chain, **find the real device directly in the members of the device wrapper**
(`FindInnerBySlots`: an object where at least 80 of the 119 vtable slots point into `d3d9.dll`, confirmed with `QueryInterface(IDirect3DDevice9)`).
The fingerprint is taken from that heap vtable to find the original `Present`/`Reset`. Result: hook → SR context → weaver → `first weaved frame: 3840x2160`,
weaving confirmed by eye on the panel (2026-09-23). Injecting with `Tridef3D_Play_SR.exe` without administrator rights also works (because Steam starts the game with normal rights).

Gone Home (DX11, 64-bit) + TriDef 3D: TriDef's DXGI layer (`TriDefDXGI64.dll`) also returns the swap chain as a complete wrapper, so at first
0 hooks were installed. `Present`/`Present1`/`ResizeBuffers` are hooked through the same fallback path as for the DX9 device (`FindInnerBySlots` finds the real swap chain with a dxgi.dll vtable in field 1 of the wrapper,
confirmed with `QueryInterface(IDXGISwapChain)`). Result: weaver created →
`first weaved frame: 3840x2160`, two `ResizeBuffers` calls passed, the game kept running (2026-09-23).
Left 4 Dead was rechecked for regressions with the same build (the swap chain path still works).

### 2026-11-13: DX11 with the upscale hooks

American Fugitive (DX11, 64-bit, Unity 2018.4) + TriDef 3D on the Helios3D (4K panel, 200% scaling), build with the DX11 `upscale` hooks:

- All 12 DXGI hooks in place 40 ms after the temporary swap chain (field 1 of TriDef's wrapper again); six of them already jumped into
  `gameoverlayrenderer64.dll` (Steam overlay) and were chained.
- The game's swap chain existed before the hooks. `first weaved frame: 3840x2160`, then three `ResizeTarget` / `SetFullscreenState(FALSE)` /
  `ResizeBuffers` rounds (1920x1080, 3840x2160, 3840x2160) passed and the game kept running.
- **The upscale path itself did not run**: the game applies its own display settings from its save profile and ended up in a borderless
  window at 3840x2160, never asking for exclusive fullscreen. Still to be tried on a DX11 game that does.
- Earlier launches the same evening: once the temporary swap chain took 8 s and its wrapper held no swap chain (hence the cache and the
  probe), once the in-game probe came back empty (TriDef in the child process), and one launch crashed inside `TriDefD3D1164.dll` about
  a second after the hooks went in, before any of them logged a call. Not seen again in the next launch.

## License

MIT — `LICENSE` at the repository root. The included [MinHook](https://github.com/TsudaKageyu/minhook) is BSD-2
(`third_party\minhook\LICENSE.txt`). The SR SDK and runtime are not included — they belong to Leia/Acer.

## Where this folder lives

It was originally `weave\` in [SRCapture3D](https://github.com/nautymac/SRCapture3D), and on 2026-09-27 it moved to `srweave\` in this repository
(`tridef3d-win11-injector`) — because it is always used together with the launcher that injects this DLL with `--sr`.
The history is preserved.
