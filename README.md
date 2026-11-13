# TriDef 3D Injector (Windows 11 fix)

A replacement launcher/injector for **TriDef 3D Ignition** — the stereoscopic-3D
driver by DDD (defunct since ~2017) — that works reliably on modern Windows 11
and modern games, without touching or redistributing any of TriDef's own
binaries.

Supports **DirectX 9 (32-bit) and DirectX 11 (64-bit) games**, using TriDef's
own real rendering DLLs for both. See [DirectX 9 support](#directx-9-support)
for the one thing that has to be right for D3D9: DLL load order.

## What this actually solves: the Ignition pop-up

If you press **Play** in TriDef 3D Ignition on Windows 11, you get a dialog
saying the game *"did not use Direct3D 9, 10 or 11"*, and the game runs in
plain 2D. That pop-up is the whole reason this project exists.

**This tool is a way around that pop-up.** It bypasses Ignition's broken
launch path entirely: you still register the game in Ignition once (so its
per-game 3D profile is available), but you launch through
`Tridef3D_Play.exe` instead of Ignition's Play button. The injection is
done from scratch, against the correct process, so TriDef's real DLLs hook
the game and you get stereo 3D with no dialog at all.

The pop-up isn't a licensing or compatibility check — it's a post-mortem
report. Ignition watched the wrong process (a throwaway `steam.exe`), saw
no Direct3D in it, and told you so. Details in
[Why this exists](#why-this-exists).

## Quick start

1. Install [TriDef 3D](https://en.wikipedia.org/wiki/TriDef_3D) (your own
   existing install/license — this project doesn't provide one).
2. Add the game once in TriDef 3D Ignition's own UI (you never need to
   actually launch it from there — in fact, don't; that's the pop-up).
   Ignition doesn't need to be running afterwards; the tool works with it
   open or closed.
3. Run `Tridef3D_Play.exe` — from [Releases](../../releases), no Python
   required.

A window opens (no console): the games you've registered in TriDef 3D
Ignition - Steam games and games registered by their exe (GOG, EA app, Epic,
disc installs) - with the one you most recently launched (or last clicked in
Ignition) at the top. Pick one and press **Launch in 3D** (or double-click,
or Enter). What happens next is shown in the log pane at the bottom, and
also written to `launcher.log` next to the exe. The UI is Korean when
Windows' display language is Korean, English otherwise; force it with
`--lang ko` or `--lang en`.

Name the game on the command line to skip the list and launch right away:

```
Tridef3D_Play.exe "Left 4 Dead"
```

`--console` gives the old terminal flow instead (numbered list, plain
output) for scripting; `--dry-run` shows what would be injected without
launching anything. The released exe is a windowed program with no terminal:
there, `--console` together with a game name runs it with no window at all
and writes the output to `launcher.log` next to the exe. That is how another
program starts a game through it (Geo Gaming Hub does).

### Games that must be started by their own launcher

Some games only run when their launcher starts them. GTA V's `GTA5.exe`
won't run on its own: `PlayGTAV.exe` (the Rockstar Games Launcher) has to
start it. A GP4 install with mods may have CSM start `GP4.exe`. For these,
pick the game and press **Launch method...**:

- **Automatic** — the default and the old behaviour: Steam games through
  `steam://`, any other game started from its exe.
- **Via launcher** — the tool starts the launcher you give it (an exe, a
  shortcut, or an address such as `steam://rungameid/271590`), then waits
  for the game's own exe and injects the moment the launcher starts it. A
  launcher-looking exe in the game's folder (`Play*.exe`, `CSM*.exe`,
  `*Launcher*.exe`) or the game's Steam address is filled in for you.
- **Wait only** — the tool starts nothing. Press **Launch in 3D**, then
  start the game however you normally do: its launcher, a desktop shortcut,
  CSM. The tool injects the game's exe as soon as it appears.

In both launcher modes the game stays registered by **its own exe**
(`GTA5.exe`, not `PlayGTAV.exe`). That exe picks the 32/64-bit DLL set, and
it's the process that gets injected. Only a process at that exact path
counts; a same-named exe from another folder is left alone. The tool waits
up to 10 minutes, because a launcher may update or ask you to sign in first.
The status line counts down, and **Cancel** stops the wait. If the launcher
starts the exe more than once, each new copy is injected too.

The setting is saved per game in its Ignition registry key (`Play3DMode`,
`Play3DLauncher`, `Play3DLauncherArgs`), so Geo Gaming Hub and `--console`
use it as well. To set it for one launch from the command line:

```
Tridef3D_Play.exe "GTA V" --wait
Tridef3D_Play.exe "GTA V" --via "D:\Games\Grand Theft Auto V\PlayGTAV.exe"
Tridef3D_Play.exe "GTA V" --wait --timeout 900
```

Things to know:

- **GTA V Enhanced (2025) is DirectX 12 only**, and TriDef has no DirectX 12
  support. Use GTA V Legacy (DirectX 11, `GTA5.exe`).
- **Story mode only.** GTA Online runs BattlEye anti-cheat. Injecting DLLs
  into a game protected by anti-cheat can be blocked or get the account
  banned. This tool does nothing to get around anti-cheat.
- If the launcher runs the game **as administrator**, a tool without those
  rights can't inject into it. The log then says so: run TriDef 3D Play as
  administrator. When the tool runs as administrator, "Via launcher" starts
  a launcher that has no arguments through Explorer, so the launcher and
  the game still get your normal rights.

`Tridef3D_Play.exe` is a single self-contained executable — put it anywhere
and run it, nothing to install. (`Tridef3D_Play.bat` is a leftover wrapper
from the console days; double-clicking the exe is all you need now.) Works identically for 32-bit or 64-bit games
— the right DLL set is picked automatically. The only extra file is
`Inject32.exe`, which must sit in the same folder **for 32-bit games only**
(see [How it works](#how-it-works)).

## Game profiles: what you get with and without one

TriDef shipped ~800 hand-tuned per-game profiles, and the profile is what
produces real depth:

- **With a matching profile** — TriDef reconstructs proper stereo geometry.
  Real depth, correct separation and convergence, adjustable with TriDef's
  own hotkeys.
- **Without a profile** — the image is still split side-by-side, but it's a
  flat SBS pair with no actual depth. Both halves are effectively the same
  view. It *looks* like 3D output to a display, but there's nothing to see
  in stereo.

So if a game injects fine yet looks flat, the injection isn't the problem —
that title has no TriDef profile.

How the injected DLL finds the profile: `TriDefIgnition.dll` reads
Ignition's `LastGameName` registry value and looks up that game's
`Profile` path — it has no other way of knowing which game it landed in.
Ignition's UI writes `LastGameName` whenever you click a game there. This
tool writes it for the game you're launching, so you get that game's
profile and not whichever one was last selected in Ignition.

## Why this exists

TriDef 3D shipped with ~800 hand-tuned per-game profiles, but the bundled
`TriDefInjector64.exe` is fragile on today's systems for two unrelated
reasons:

1. **Wrong process.** When a game is registered as a Steam title, Ignition
   launches it via `steam.exe steam://rungameid/<id>`. Steam is already
   running as a long-lived process, so that call doesn't spawn the game —
   it just signals the existing Steam client, which then spawns the real
   game as *its own* child. Ignition never sees that child; it hands the
   injector the PID of the throwaway `steam.exe` launch instead, so the
   3D hook ends up watching Steam itself, not the game. (Confirmed
   directly: logging the actual argument Ignition passes shows exactly
   one PID, and it's steam.exe's. This is the source of the
   "this game did not use Direct3D 9, 10 or 11" pop-up — it watched the
   wrong process, which indeed never used Direct3D.)
2. **Naive memory search.** The injector allocates memory for its payload
   by linearly scanning *upward only* from the target module's base
   address. Games in 2016 (when this was last updated) loaded a few dozen
   DLLs; a modern game can load 100+, often filling the address space all
   the way to the top — so the search comes up empty and injection fails
   silently (exit code 4). A follow-up attempt to just binary-patch this
   search logic hit a deeper wall: the offset math is 32-bit-truncated, so
   the allocated memory has to land *near* the target module regardless of
   how the search itself is tuned — not fixable without emitting different
   machine code entirely.

Reverse-engineering both of these led to a small, from-scratch injector
that sidesteps both problems entirely instead of patching the 2016-era
binary. Ignition's own "Play" button remains broken — always launch
through this tool.

## How it works

- **Launch through the `steam://` protocol:** `steam://rungameid/<id>`,
  opened via the shell handler. That's what makes Steamworks games
  initialize normally instead of detecting "not launched by Steam" and
  silently relaunching themselves.
- **Games that are not Steam games are started from their exe.** A game
  registered in Ignition by its exe, with that exe outside every Steam
  library, has no `steam://` to go through: the exe is started directly, in
  its own folder (or the registration's `Dir`), with the registration's
  `Argument`. If the game belongs to another store, the exe is often only a
  stub that hands over to that store's launcher (EA app, Epic Games
  Launcher, Ubisoft Connect) and exits; the launcher then starts the real
  game as a new process with the same name. The tool keeps watching for 90
  seconds and injects that process too, and stops watching once an injected
  process has stayed up for 15 seconds. Run without administrator rights the
  game starts with normal rights, which is what you want; an exe that itself
  demands elevation needs the tool started as administrator. When the stub
  is not enough (GTA V, GP4 with CSM), set the game's launch method to *Via
  launcher* or *Wait only* (see
  [above](#games-that-must-be-started-by-their-own-launcher)). Then the
  game's exe is never started by the tool; it is only waited for.
- **Poll for the new process at native speed** (a tight loop over
  `CreateToolhelp32Snapshot`) and inject the instant it appears. No
  thread suspension is used: freezing a brand-new process's only thread
  is very likely to freeze it *while it holds its own loader lock*, which
  would deadlock the injection thread forever. Plain speed avoids that.
- **Only the real game exe counts.** If you added the game to Ignition
  by pointing it at the exe, that exe is used as-is. Games added as Steam
  titles only record `steam.exe` there, so for those the target is picked
  from the install folder by name (an exe matching the folder name wins,
  e.g. `BinaryDomain.exe` in `Binary Domain`), skipping launcher,
  updater, crash-handler and configuration/options windows; the skipped
  ones are listed in the log. Some games (Binary Domain) have Steam open a
  configuration window first and only spawn the real game when you press
  Start in it — the tool ignores that window and keeps waiting (up to
  three minutes) for the actual game process, so just click Start as
  usual. Before v3.1.0 the configuration window was mistaken for the game,
  got the DLLs, and the real game then ran in 2D.
- **Standard `LoadLibraryW` + `CreateRemoteThread` injection** — the same
  well-understood technique used by tools like ReShade and 3DMigoto —
  loading TriDef's own real DLLs from wherever the user's existing TriDef
  3D install already has them:
  - **64-bit games:** `TriDefIgnition64.dll` + `TriDefD3D1164.dll` +
    `TriDefDXGI64.dll` (DirectX 11)
  - **32-bit games:** `TriDefIgnition.dll` + `TriDefD3D9.dll` (DirectX 9)

  For 32-bit targets, a 64-bit process can't correctly resolve
  `LoadLibraryW`'s address inside a 32-bit (WOW64) target, so the actual
  injection step is delegated to the bundled `Inject32.exe` helper.
- Before launching, the tool sets Ignition's `LastGameName` to the game
  being launched, which is how the injected DLL finds that game's profile
  (see [Game profiles](#game-profiles-what-you-get-with-and-without-one)).
  It doesn't touch anything else in Ignition's registry.

This repo contains **no TriDef binaries** and never copies or bundles
them — it only calls `LoadLibraryW` on paths already present from the
user's own licensed install (read from the registry TriDef itself
writes at `HKLM\SOFTWARE\WOW6432Node\DDD`). You need TriDef 3D installed
yourself for any of this to do anything.

## DirectX 9 support

For a long time TriDef's D3D9 DLL, injected with a plain `LoadLibraryW`,
seemed to sit inert: it loaded fine but never hooked anything, and the
game ran in plain 2D. That looked like an activation path only TriDef's
own injector stub could set up.

**The actual cause was load order.** `TriDefIgnition.dll` must finish
initialising before `TriDefD3D9.dll` is loaded; the D3D9 DLL loaded first
stays inert for good. The 32-bit helper used to fire both `LoadLibraryW`
remote threads at once to save time, which made that order random — so
the same command worked about one launch in three on Left 4 Dead, and
every "fix" tried in between (Steam flags, profile changes, whether
Ignition was running) merely coincided with a lucky or unlucky roll.
The bundled `Inject32.exe` is now a 4 KB native helper
([native/inject32.cpp](native/inject32.cpp)) that loads the DLLs strictly
in the order given, one at a time. With that, Left 4 Dead (Source
engine), The Cave and Torchlight (both different engines) render in
stereo every launch, with or without Ignition open. The 64-bit
in-process path always loaded sequentially, which is why DirectX 11
never showed the problem.

Confirmed so far: Left 4 Dead, The Cave, Torchlight (DirectX 9, 32-bit)
and Gone Home (DirectX 11, 64-bit). Left 4 Dead, The Cave and Gone Home
were also each confirmed with the Steam flags removed.

**About the Steam flags.** During that investigation a forum tip (the
"Getting TriDef working with Steam games" thread on the MTBS3D forums)
suggested launching Steam with `-no-browser -no-cef-sandbox`. It happened
to be in place for the first success, so for a while it looked like the
fix. Controlled runs with sequential loading and no flags work just as
well on Left 4 Dead, The Cave and Gone Home, so the tool doesn't use
them. A backup build that did (`Tridef3D_Play_steamflags.exe`) shipped
from v3.0.0 to v3.2.1 and was removed afterwards; nothing ever needed it.

**One API set per process.** Do not inject the D3D9 and D3D11 sets
together. `TriDefIgnition(64).dll` is shared state for both; loading both
hook DLLs at once makes TriDef report "this game did not use Direct3D"
and render nothing — reproduced on Gone Home. That's why the DLL set is
chosen by bitness rather than injecting everything and letting the game
pick.

**Current limitation:** the set is picked by exe bitness — 32-bit gets
the D3D9 set, 64-bit gets D3D11. A 32-bit DirectX 11 game isn't covered
yet (no such title was available to test against). Static detection of
which API a game uses doesn't work: Unity and Source both load their
Direct3D backend dynamically at runtime rather than importing it.

## SR panels (SpatialLabs / Simulated Reality)

`Tridef3D_Play_SR.exe` (or `Tridef3D_Play.exe --sr`) does everything above
and then injects one more DLL after TriDef's: `sr\x86\SRWeaveDX9.dll` for
32-bit games or `sr\x64\SRWeaveDX11.dll` for 64-bit ones. That DLL is built
from [`srweave\`](srweave/) in this repo (`srweave\build.ps1`; the launcher
also accepts it at `srweave\bin\<arch>\`) and weaves TriDef's side-by-side
output for a lenticular SR panel inside the game process, right before `Present` - no capture, no extra
frame of latency, exclusive fullscreen works. Needs the SR / SpatialLabs
runtime installed (the 32-bit runtime too for 32-bit games). A game running
fullscreen below the panel's resolution is weaved at the panel's resolution
(`upscale`, on by default - see [`srweave\README.md`](srweave/README.md)), so
an old game need not be run at 4K with a tiny interface. Confirmed for
DirectX 9; the DirectX 11 version is built but not yet tried on a game that
runs fullscreen below the panel's resolution. Hotkeys in
the game: Ctrl+Alt+W weave on/off, Ctrl+Alt+S swap eyes, Ctrl+Alt+T
red/blue test pattern, Ctrl+Alt+L lens. Log and `SRWeave.ini` sit next to
the DLL. Confirmed on Left 4 Dead, Binary Domain (DX9) and Gone Home (DX11).

## Requirements

- Windows 10/11, 64-bit
- [TriDef 3D](https://en.wikipedia.org/wiki/TriDef_3D) installed (abandonware —
  you'll need your own installer/license; this project doesn't provide one)
- The target game added once in TriDef 3D Ignition's own UI (so it's
  registered under `HKCU\SOFTWARE\DDD\TriDefIgnition\Games\<name>`) —
  you never need to launch it *from* Ignition, just add it there once
- For a Steam game: Steam, with the game installed. Other games only need
  to be registered in Ignition by their exe
- Administrator privileges only when the game itself runs elevated
  (injection needs the same rights as the game; a game started by Steam or
  from its exe runs with normal rights)
- Python 3.9+ if running from source; no Python needed if using the
  prebuilt `Tridef3D_Play.exe` from [Releases](../../releases)

## Running from source

```
python play3d.py                             # the window
python play3d.py "Left 4 Dead"               # window, launches right away
python play3d.py "Left 4 Dead" --console     # terminal flow, no window
python play3d.py "Left 4 Dead" --dry-run     # show what it would do, don't launch
```

For 32-bit games this still needs `Inject32.exe` next to `play3d.py` (grab
it from a release, or build it as below).

## Building it yourself

```
pip install pyinstaller
pyinstaller build/Tridef3D_Play.spec --distpath .
pyinstaller build/Tridef3D_Play_SR.spec --distpath .                 # SR panel variant
powershell -ExecutionPolicy Bypass -File native/build_inject32.ps1   # Inject32.exe (needs MSVC x86 tools)
```

`Inject32.exe` is header-free and CRT-free C++, so it only needs the
MSVC x86 cross compiler plus `kernel32.lib`/`shell32.lib` import
libraries; edit the two paths at the top of the build script.

## Legal note

This is an interoperability tool for software you already own: it loads
DLLs from your own existing, licensed TriDef 3D installation into
processes on your own machine. It does not crack, patch, or redistribute
TriDef's binaries, and does not circumvent any license/activation check.
Standard disclaimer applies: use at your own risk, on software you're
entitled to run.

## License

MIT for the code in this repository (see [LICENSE](LICENSE)). This does
not extend to TriDef 3D itself, which remains the property of its
original owner and is not included here.
