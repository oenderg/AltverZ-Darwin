# Windows (ARM64)

The runtime built for Windows on ARM: the game's own ARM64 code runs natively, loaded at run
time by the runtime's ELF loader (`husk-tl-ld.c`), with no conversion step. Work in progress.

## What is different from the Darwin build

- **Loading.** Windows lets a process run memory it wrote, so the libraries are loaded from the
  APK at start-up into one read-write-execute region (`husk-tl-xmem.c`), as Husk does with a JIT.
  The mod installs its hooks itself, as on Android.
- **x18.** Windows keeps the thread's TEB in x18. The loader rewrites every guest instruction that
  names x18 to use a "virtual x18" in a TEB TLS slot (the same rewrite the Darwin loader does, with
  the slot found through x18 instead of `tpidrro_el0`).
- **Caches.** User code may not run `dc cvau`/`ic ivau` on Windows: the guest's reads of CTR_EL0
  answer "coherent", and the host flushes with `FlushInstructionCache`.
- **The C library** (`husk-tl-bionic-win*.c`): written for Windows' LLP64 ABI from the four
  libraries' import list. `long` is 32 bits and `wchar_t` 16 on Windows, so nothing whose
  signature or struct uses them is passed through; stat, dirent, tm, timespec, FILE, the pthread
  objects, jmp_buf, z_stream, errno values and open() flags are all converted.
- **Assembly** in the shared files spells symbols with `TL_ASM_NAME` (no underscore on COFF).

## The game program (`PvZ2 Reflourished.exe`)

`runtime/win/build-win.sh game` builds the installed program from the shared driver, the Windows
host (`runtime/tools/pvz2-windows.c`), the settings window
(`runtime/tools/pvz2-windows-settings.c`) and the updater glue
(`runtime/tools/pvz2-windows-updates.c`). `runtime/win/build-win.sh game-portable` builds the
zip's program: the same sources with no updater at all. The installed one links WinSparkle
(`prebuilt/winsparkle/arm64`, fetched by `runtime/win/fetch-winsparkle.sh`) and needs
`WinSparkle.dll` beside it; the portable one neither links nor ships it. Both need `libEGL.dll`
and `libGLESv2.dll` (ANGLE) beside them, and `Game/pvz2.apk` (with `Game/1.5.0.main.tar` when
the APK is the slim one).

The x64 program (`runtime/win/x64/build-x64.sh`) takes the same `game`/`game-portable` targets
and links `prebuilt/winsparkle/x64` for the installed one.

### The x64 program from a Mac or Linux

The release workflow builds the x64 program in MSYS2's CLANG64 shell on Windows. The same program can be
cross-built on a Mac or Linux, with no Windows and no MSYS2:

```sh
TL_WIN_TOOLCHAIN=<toolchain folder> runtime/win/build-x64-cross.sh game-portable
```

It needs what the ARM64 build needs (`runtime/win/setup-toolchain.sh` unpacks llvm-mingw; `LLVM_MINGW` names
another copy, a Linux host's own release) and `cmake`, `ninja`, `git`, `curl`, `zstd`, `python3` and a `clang`
for the one helper ScarletNX runs while it builds. The script then:

1. unpacks the MSYS2 CLANG64 package pinned in `runtime/win/x64/cross/msys2-sysroot.txt` (version and SHA-256
   hash, the same version as `msys2-clang64.txt`): `libwinpthread-1.dll`, the one DLL the program ships with
   (`runtime/win/x64/cross/setup-sysroot.sh`);
2. builds ScarletNX's recompiler library at the pinned commit with `scarletnx.patch` for x86-64 Windows
   (`x64/scarletnx/build-scarletnx.sh` with `X64_CROSS_SYSROOT` set; ScarletNX's own CMake supports this
   cross-build, its `windows-cross` preset);
3. builds the program (`x64/build-x64.sh`, same script, llvm-mingw's x86-64 tools) and collects the DLLs it
   needs (`x64/collect-dlls.sh`) into `out/win-<profile>-x64-runtime`, which `package-zip.sh` and
   `build-installer.sh` take as `--x64-runtime`.

The compiler, C runtime and Windows headers are llvm-mingw's; only `libwinpthread-1.dll` comes from MSYS2, so
it is the same file the MSYS2 build ships. ScarletNX's recompiler makes the game's code itself (its own x86-64
back end; there is no LLVM in it since its commit c2057750a3), and the program's own C++ (the dark mode shim)
links libc++ and libunwind statically in both builds, so the program imports only `libwinpthread-1.dll` besides
Windows' own. `collect-dlls.sh` stops when a
program imports a `lib*.dll` it cannot find, so a missing runtime DLL fails the build, not the player's start.
A cross-built program starts, translates the game from scratch and plays under CrossOver on a Mac; the MSYS2
build stays the one the release workflow publishes until the cross-built one has run on a Windows PC. The
workflow cross-builds it on every Windows run (`windows-x64-cross`) and starts it twice in the MSYS2 zip's place
(`smoke-x64-cross`); neither holds a release back.

## ANGLE

The program draws through ANGLE over Direct3D 11: `libEGL.dll` and `libGLESv2.dll` beside it,
and `d3dcompiler_47.dll`, which ANGLE's D3D11 backend loads to compile shaders. The zips carry
our own build of ANGLE, for x64 and ARM64, from one pinned commit (`runtime/win/ANGLE_COMMIT`,
the commit Chrome 158.0.8127.18 builds ANGLE from).

`runtime/win/build-angle.cmd` builds it from a prompt on a Windows PC with Visual Studio (the
C++ workload for x64 and ARM64) and the Windows SDK the commit's build names:

```bat
runtime\win\build-angle.cmd             both architectures
runtime\win\build-angle.cmd arm64       one of them, x64 or arm64
set ANGLE_COMMIT=<sha> & runtime\win\build-angle.cmd
```

It fetches depot_tools and ANGLE into `out\win\angle-build`, drops the DEPS entries a D3D11
renderer does not need, runs `gclient sync`, `gn gen` with the Vulkan, desktop GL and WGPU
backends off, then `autoninja libEGL libGLESv2`, and leaves the DLLs, `commit.txt`,
`gn-args.txt` and ANGLE's `LICENSE` in `prebuilt\win-<arch>`.

`.github/workflows/angle-windows.yml` runs that script on `windows-2025` for both architectures
at once and uploads one artifact per architecture. Those builds live as zips in the private
draft release `build-inputs`, not in git; `runtime/win/fetch-angle.sh` downloads and checks them
into `prebuilt/win-*`, and the READMEs there name the run. docs/windows-shipping.md has the pinned commit,
the build arguments and how to refresh them.

## Dark mode

The host's own windows follow Windows' light or dark mode: the Settings window, the game data
download window, the x64 preparing window, and the game window's title bar. The game's picture
is never themed. Light mode stays Windows' own light appearance.

The theming is [win32-darkmodelib](https://github.com/ozone10/win32-darkmodelib) commit
`e8ec95ba631462f01e238e63f7d06c1e6829a7a1` (2026-10-10; upstream has no releases or tags).
Its sources are not in git: `runtime/win/fetch-darkmodelib.sh` puts that commit in
`runtime/third_party/darkmodelib` (a nested repository, ignored like the other third-party
folders), then applies `runtime/win/darkmodelib-delayload.patch`. The patch is ours: a
delay-loaded import's slot holds the loader's thunk until the import is first called, and saving
that thunk as the hook's true function made the hook call itself; the patch saves the target DLL's
real export instead. `runtime/win/build-darkmode.sh` calls the fetch and builds `src/*.cpp` as a
static C++ library with the llvm-mingw toolchain, linked into the .exe for ARM64 and x64. Our C
host calls it through `runtime/tools/pvz2-windows-darkmode.cpp`, because the library's functions
are `extern "C"` inside `namespace dmlib` and C cannot name them. The fetched files are changed
only by that patch.

It is MPL 2.0 with some MIT-covered files; the license texts arrive with the fetch
(`LICENSE.md`, `LICENSE-MIT.md`). To update it, change `PIN` in `fetch-darkmodelib.sh`, delete
`runtime/third_party/darkmodelib`, and build again; redo the patch against the new commit.

## Folders

| What | Normal | Portable (`portable` beside the .exe) |
|---|---|---|
| Settings file | `%APPDATA%\PvZ2 Reflourished\settings.ini` | `<exe>\data\settings.ini` |
| The game's state: config, reminders, Nimble | `%APPDATA%\PvZ2 Reflourished` (`config\pvz2-config`, `pvz2-reminders.tsv`, `nimble-persistence.tsv`) | `<exe>\data` |
| The game's saves (`/sdcard/Android/data/<pkg>`) | `%APPDATA%\PvZ2 Reflourished\sdcard\Android\data\<pkg>` | `<exe>\data\sdcard\Android\data\<pkg>` |
| Game data: the OBB, the CDN archive, the x64 translation cache, `pvz2.log`, `cache\` | `%LOCALAPPDATA%\PvZ2 Reflourished` | `<exe>\data` |

`TL_DATA` overrides all of it for tests: everything (settings, saves, game data) goes in that
one folder, so a scripted run touches nothing else. The log, `pvz2.log`, is in the game data
folder and every launch names the three folders in it.

## Settings

`settings.ini` is a plain INI file:

```ini
[keys]
seed1=1
...
seed8=R
shovel=S
fastForward=Tab
plantFood=F
collectSun=Space
powerup1=Z
powerup2=X
powerup3=C
[window]
startFullScreen=0
resizeMode=Fixed
confirmQuit=1
fixedAspect=display
fullScreenState=0
x=...
y=...
width=...
height=...
maximized=0
```

An empty value means "None" for that shortcut. A missing file or a broken value means the
defaults. The Keyboard page of the settings window (Settings... in the window menu or the
taskbar jump list, or Ctrl+,) records a key by clicking its field and pressing the key;
Escape cancels, Delete clears, and a key another shortcut already uses is refused with that
shortcut's name.

The game's taskbar button (and a pinned or Start menu shortcut) has a jump list with
Settings..., plus Check for Updates... in the installed build. A second start, from the jump
list, a double click or a shortcut, hands its request to the running game and quits before it
loads anything. The named mutex is keyed by the data folder's lowercased absolute path, so a
TL_DATA or portable folder is a different game and can run beside the normal one.

The normal installed process, its windows and its Start menu/desktop shortcuts use
`io.github.oenderg.reflourished`. Portable builds and explicit `--data`/`TL_DATA` runs append
the data-folder key to that identity; the download, preparing, game and Settings windows
explicitly keep it. Each identity has its own taskbar group and jump list, whose task links
name that executable and data folder. The list is committed once at startup, before the OBB
download can show a button, so it cannot expose a previous copy's Settings task while downloading.

A hidden startup receiver holds the handover endpoint before the game window exists. A
Settings or Check for Updates request during download shows a closable acknowledgement and
is remembered until host initialization is complete. No Settings callbacks run against an
uninitialized host. Requests during translation open their windows immediately; they do not
wait for the game's first frame. Repeating a request does not start another game or truncate
the owner's log. Cancelling the download cancels that launch and its queued requests.

The Settings window can be resized by its edges and corners (no maximize button). It never gets
smaller than the size it opens at, at the window's DPI: `WM_GETMINMAXINFO` holds the edges and
`WM_WINDOWPOSCHANGING` holds `SetWindowPos`/`MoveWindow` callers such as AltSnap. The tab area fills
the window, the buttons keep to the bottom right, and sliders, drop-downs, paths and text widen
with it (up to a readable width).

Settings has four tabs: General, Gameplay, Keyboard and About. General selects Fixed
or Adapt mode and, in Fixed, the startup aspect (`display`, `game`, `16:9`, `16:10`,
`3:2`, `4:3`, `21:9`). Fixed constrains interactive resizing to the startup aspect;
Adapt starts in the window's shape, between 4:3 and 2.4:1. Changing mode or aspect
moves the window's rule at once (Fixed resizes the window to the new shape), but the game
keeps the shape it started in until it restarts. Current display uses that monitor's shape,
without bars in full screen on supported display shapes. The game's own aspect keeps bars on
a differently shaped monitor. Size, place and full-screen state are always saved.
The game picks its art once, at start-up, so its surface starts at least the design's
804 lines tall even in a smaller window; the picture is stretched into the window
until the game is past its start. The saved window size itself is unchanged.
`keepSizeAndPlace` and `keep_window` are ignored; old `adaptShape=1` (or `adapt=1`)
migrates to Adapt when there is no `resizeMode`. The older keys and pointer
preferences keep their meanings. Pages scroll when the DPI leaves too little room.
Ask before quitting is on by default. Close, Alt+F4 and the system menu's Close
share a Quit/Cancel prompt; only Quit runs the existing background-and-save path.

### The fit buttons

The game lays its screen out once, when it starts. When the window's client shape differs from
that layout by more than 2% (a resize in Adapt, a snapped or maximized window, a new shape
chosen in Settings) the picture keeps the game's shape with black bars, and two round buttons
appear in the larger bar, as on the Mac: never in full screen and not while the game starts.
They are drawn in the window's own paint, with hit testing in its mouse messages (the picture is
a child window, so they never take a click from the game), at 36 px at 100% DPI scaled with the
window's DPI, and they shrink in a narrow bar and disappear below about 20 px.

- **Restart (clockwise arrow).** Starts a new copy of the same program with the same arguments
  (`--data` and so on; the portable folder and `TL_DATA` carry over by themselves) plus
  `--relaunch --frame=x,y,w,h` (and `--maximized`), then closes this copy the normal way, so the
  game saves, without the quit confirmation. The new copy waits up to 30 s for the instance
  mutex instead of handing over to the old copy, opens at that frame, takes its startup shape
  from it and appends to the same `pvz2.log`. If the new process does not start, the line
  `windows: the restart did not start` is logged and the game carries on.
- **Trim the bars (cross).** The window's client area becomes exactly the picture drawn now, and
  the window moves so that the picture stays where it is on the screen: only the black bars go,
  and the size the player chose stays. A maximized window is restored first. In Fixed the window
  then keeps the game's shape until the next start (the shape chosen in Settings is kept for then).

`runtime/win/build-win.sh settings-test` builds `out/win/rfl-settings-test.exe`,
a native Windows test of defaults, old INI migration and round-trip persistence.
It uses and deletes its own temporary INI, never the player's settings.

The shortcuts are the Mac host's, from `runtime/tools/pvz2-keys.h`: 1-4, Q W E R, 5 and T pick seed
packets 1-10, S the shovel, F plant food, Tab fast-forward, Space collects suns and coins, and
Z X C the level's power-ups. They use the game's own card press and shovel, as on the Mac.
Gameplay offers the in-level key labels, pointer preview and cross brightness. The pointer
preview ticks at the display's refresh rate with a high-resolution timer, and the plant follows
mouse moves between ticks.

## Updates

The installed build updates itself with [WinSparkle](https://winsparkle.org) 0.9.4. Once a day
it reads the Windows appcast (`sparkle/windows-appcast.xml` on the default branch); "Check for
Updates..." in the window menu and the taskbar jump list, and "Check Now" on Settings' About
page, check at once. The
About page's Updates section (absent from the portable build) has "Check for updates
automatically", on by default (`[updates] automaticChecks` in `settings.ini`), the last check
time, and the check button. Every setup program the feed offers is signed with the project's
EdDSA key, the key that also signs the Mac's DMG; an update is installed only when its
signature verifies. Before the setup runs, WinSparkle calls the host back: the game hears
Android's background event, saves, and exits, and the silent setup starts the new version
again. The feed, the key and the release side: docs/windows-shipping.md.

The portable build carries no updater and no `WinSparkle.dll`; its "Check for Updates..."
opens the releases page in the browser instead. `TL_PVZ2_OPEN_URL=log` makes the host log
that link without opening it, as on the Mac, for tests.

## The game's data (the OBB)

A Windows zip carries no OBB (the game's 1.3 GB of assets), so the first start downloads it
before the game runs, as the Mac and iPad slim apps do: from the link in
`runtime/win/pvz2-obb-win.h` (the first `obb_urls` entry in `data/game-1.5.0.json`, which the
Mac build writes into its Info.plist), checked against the same size and sha256, and put in
`<data>/sdcard/Android/obb/com.ea.game.pvz2_rfl/` through a `.part` file and an atomic move.
A small window shows the progress and a Cancel button; a failure explains itself and offers
Try Again, which resumes a stopped download with a Range request. The window needs about
256 MB more than the OBB free; an old copy is removed first when space is short. The checks
and messages are the Mac client's.

## The key labels in levels

With "Show keys in levels" on (Settings, Gameplay; the default), the host draws the key
that works each control on the control: the seed packets, the shovel, fast-forward, plant
food and the level's power-ups. The driver publishes where the controls are and whether
the board is live (`tl_pvz2_badges`, the same snapshot the Mac and iPad read); the host
draws the key on a click-through layered window over the picture in the Mac's style: yellow
with a thick dark outline and no plaque, so the game shows between and around the letters.
It hides unless the board is live. The label comes from the same settings the keyboard
reads, so a remapped key changes at once; `level-ui.ttf` (beside the program) draws the
letters and digits. It has no Tab or arrow symbols, and the system symbol fonts are too thin
to survive the outline, so the host draws those five as filled paths (a fat arrow, and Tab's
arrow into a bar), sheared like the Mac's italic. Without the file the labels use Segoe UI.

## Import and export

The game's Settings > Import/Export entries use Windows' common item dialogs,
owned by the game window on its UI thread. Imports choose a file (quests use a
`.zip` filter); exports suggest the game's timestamped name. Opening a picker
leaves full screen and stays windowed afterwards. The game keeps rendering while
the dialog is open; cancel changes nothing. Invalid levels show "Level Not Imported".
Save imports go to the resolved saves folder's `files/No_Backup/pp.dat.imported`,
which the game's save loader picks up on restart. The application manifest selects
UTF-8 for Windows' narrow file APIs so the driver's paths retain Unicode names.

## Live content

`husk-tl-cdn-win.c` fetches the live content over WinHTTP from the project's own CDN
(`https://reflourished.ducnguyen.org/cdn/1.5.0.main.tar`), with the Mac client's rules:
only that host on https port 443, no redirects, 30 s without data and 60 s in total, the
server's `Date` required, and the body must be a complete gzip archive before it replaces
the saved copy atomically. A failed fetch answers with the saved archive dated now.

## The first x64 start

The x86-64 build translates the game before its first frame. The host shows a DPI-scaled,
light/dark window titled "Getting the game ready for your PC", explaining the one-time
translation. Our ScarletNX progress callback reports completed and total unit weight
(instructions plus four per basic-block leader), not just the number of units. The bar and
percentage therefore follow completed work even with the largest units scheduled first.

The status reads, for example, "42% · about 2 minutes left". It starts with "estimating..."
until at least five seconds of samples and 5% of the weight are available, whichever comes
later. The first estimate uses the recent five-second completed-weight rate, avoiding the
workers' initial warm-up cost. It counts down while a twenty-second post-5% sample fills,
then uses average completed weight per second since the 5% mark. Smoothing is elapsed-time
based (nominally 80/20 per five seconds), with a countdown between samples, so the 100 ms UI
timer cannot make it jump to a new guess almost instantly. There is no additional
twenty-second delay before showing the first estimate.
The largest first units can still make the first estimate conservative. It
never shows a negative estimate or one beyond half an hour; the final units show "Finishing
up..." while linking and loading complete. Every five seconds the log records percentage,
weight, completed functions, short-window weight/function rates, and the estimate.

The window closes when the game draws its first frame. A warm start with the translation
already in `<data>/translated` does not show it. A scheduled-task launch may be covered by
the foreground application because Windows prevents background apps from stealing focus;
a normal user launch is in front. The host does not override that foreground lock.

For a bounded UI test without translation, set `TL_PVZ2_PREVIEW_PREPARE=60`
in the x64 build's environment. It shows the same preparing window for 60
seconds, skips the game thread, then exits (maximum 120 seconds).
The preview feeds synthetic progress through the same estimator. With the preview enabled,
`TL_PVZ2_PREVIEW_DPI=96`, `144` or `192` tests the 100%, 150% or 200% content layout without
changing the display's scale. Outside the preview this override is ignored. The window
measures its actual client area after creation so a display/layout DPI mismatch cannot
clip the status line.

`python3 runtime/win/test-progress.py` exercises the production estimator block without
Windows or game data, including 100/120/540-second synthetic runs, gating, stalls and completion.

## Where the x64 build spends its time

`TL_X64_HOT=<seconds>` (default 5) starts a sampler in the x64 build. About every millisecond it reads
where each guest thread is (a thread whose cycle count did not move is counted as waiting) and every
`<seconds>` logs, per thread, its busy share and its busiest places: a translated guest function by its
guest address, or a host module's function as the nearest export below it (a system DLL's internal
function shows under the export before it). Time outside translated code is also listed by its caller,
the first stack word that points into the .exe (an offset for `llvm-symbolizer --obj`) or into
translated code; a hit in the .exe's data is a stale word and means nothing. Frames of 34 ms or more are
logged with the places their samples fell in, and each window ends with the host functions the guest
called most. The guest address minus `0x5a0000000000` minus libPVZ2's start (`0x1bc000`) is the offset
in `libPVZ2.so`.

Two costs it found (#36, a fast PC with a 1000 Hz mouse):

- **The floating-point control word.** ScarletNX's code checked MXCSR (STMXCSR) on every generated
  function's entry and reset it when it drifted (`snx_fp_env` in the LLVM days; its native x86-64 back
  end now does it inline, in the functions that use the host's floating point). In call-heavy guest code
  (the seed picker's list while it scrolls) that was up to half of a slow frame. Windows x64 keeps
  MXCSR's control bits callee-saved, so `scarletnx.patch` leaves the check out on Windows (and changes
  the module cache's key, so a PC translates once more) and `husk-tl-x64.c` sets the default word where
  it starts a run of translated code.
- **Polygon trimming.** The News page asks the engine to trim about 50,000 polygons to a rectangle every
  frame (GAME-NOTES, "Other things that cost time"); translated, with a host memcpy per kept corner, that
  held it at about 41 fps. The driver hooks that function on x86-64 and answers the polygons that are
  wholly inside or wholly past an edge itself (pixel-identical captures with it on and off; 172 to 175
  fps on a 175 Hz display). `TL_PVZ2_NO_CLIP_SHORTCUT=1` turns it off.

## Pointer overlay measurements

The overlay timer follows the display independently of the game's FPS and input rate. Its
worker uses a high-resolution waitable timer with absolute deadlines, skips missed slots,
and allows at most one pending UI message. Resuming after the pointer leaves the game starts
a fresh schedule rather than counting hidden time as missed slots.

`windows: pointer overlay:` counts visible updates, actual plant-window moves, and bitmap
rebuilds over the entire five-second sample. A partly visible sample understates the active
tick rate. `draws/s` includes crosshair-band changes and plant image/size changes, not moving
an unchanged plant bitmap: 28 input positions/s and 8 bitmap rebuilds/s can be normal.

`windows: pointer pacing:` separates target Hz, active timer seconds, timer wakes and UI
service Hz (normalized to active time), coalesced messages, skipped deadlines, average queue
latency and work time per tick. On a 175 Hz PC, inspect a full active sample: low wakes with
skips means timer/scheduler lateness; wakes near 175 but lower UI Hz with coalescing means UI
backpressure. Low moves/s alone means sparse or unchanged input, not a slow timer. No redraws
are forced merely to inflate a counter.

## The installer

`out/win-installer/PvZ2-Reflourished-<game>-Darwin-<version>-Windows-Setup.exe` is the setup program: one
file for both architectures. On ARM64 Windows it installs the ARM64 program, everywhere else
the x64 one. It is made with Inno Setup 7 on Windows (the release workflow, or a PC):
`runtime/win/installer/build-installer.sh` stages both trees and (with `--zip`) writes the file
to carry them to a PC, and
`runtime/win/installer/build-installer.cmd` runs `pvz2.iss` on it. It installs for the current
user without an administrator prompt into `%LOCALAPPDATA%\Programs\PvZ2 Reflourished`, makes the
Start menu entry (a desktop shortcut is a task that starts unchecked), and Windows' Installed
apps lists it with the game's icon. Neither staged tree carries a `portable` file.

What the download costs: the 1.3.0 setup is 120 MB. Its ARM64 tree is 65 MB and its x64 tree
229 MB, which share the APK and ANGLE. A separate ARM64 setup would be about 46 MB and a
separate x64 one about 74 MB, so one setup gives an ARM64 player 120 MB instead of 46 and an
x64 player 120 instead of 74. The project keeps one setup: one download link, one feed item
shape, and one file to sign.

Uninstalling deletes the program folder and `%LOCALAPPDATA%\PvZ2 Reflourished` (the OBB, the
CDN archive, the x64 translation cache and the log), then asks "Also delete your saves and
settings?" with No selected, about `%APPDATA%\PvZ2 Reflourished`; a silent uninstall keeps them.
An install over an older version (the same AppId) keeps both data folders. If the game is
running, Setup offers to close it, and a close from another program skips the game's own
"Ask before quitting" prompt (that prompt is for the player at the window) and still saves.

## Zips

`runtime/win/package-zip.sh --arch all --apk <apk> [--tar <1.5.0.main.tar>]` makes
`out/zips/PvZ2-Reflourished-<game>-Darwin-<version>-Windows-{ARM64,x64}.zip`: the portable program, ANGLE and
its license, a `licenses` folder (below), `Game/` (the APK and the CDN archive), a `portable` file and a README. The
`portable` file is what makes the program keep everything in `data\` beside the .exe (saves,
settings, the OBB, the x64 translation cache and the log), so deleting the folder removes all
of it, and the zip has no updater: its "Check for Updates..." opens the releases page. The
script takes the portable programs from `out/win-portable` and `out/win-x64-portable`
(`build-win.sh game-portable`, `build-x64.sh game-portable`), takes ANGLE from
`prebuilt/win-arm64` and `prebuilt/win-x64`, which `fetch-angle.sh` fills first (or pass
`--angle`), and the x64 program's compiler DLLs from `out/win/x64-runtime` (`--x64-runtime`).

The ARM64 program is linked statically and imports only Windows DLLs. The x64 program
imports `libwinpthread-1.dll` from MSYS2's clang64 besides Windows' own; it goes in the zip
beside the program, and Windows' own DLLs come from the system. See
`docs/windows-shipping.md` for where the ANGLE copies come from and how to refresh them.

## Licenses

Both the setup's trees and the zips carry a `licenses` folder from `runtime/win/licenses`:
`README.txt` (what each part is, its license and where its source is), our `LICENSE` as
`PvZ2-Reflourished.txt`, darkmodelib's MPL-2.0 and MIT texts and Zstandard's (both built into
the program), and for x64 also ScarletNX's GPLv3 (the x64 program as a whole is distributed
under GPLv3), libc++'s (built into it) and winpthreads' (the MSYS2 DLL beside it). ANGLE's and WinSparkle's stay beside
the program as `LICENSE-ANGLE.txt` and `LICENSE-WinSparkle.txt`. When the x64 program's DLL list
changes, update `runtime/win/licenses/x64` (the texts are in MSYS2's `/clang64/share/licenses`).

## Build

```sh
export TL_WIN_TOOLCHAIN=~/somewhere/win-toolchain   # an empty folder the first time
runtime/win/setup-toolchain.sh                      # llvm-mingw, and the two zlibs
runtime/win/build-win.sh starttest                  # out/win/rfl-starttest.exe
```

`rfl-starttest.exe <apk> <data dir>` loads the four libraries, runs their constructors and
JNI_OnLoad, and the mod's library, and logs each step.

The x86-64 programs are built on Windows, in MSYS2's CLANG64 shell:

```sh
runtime/win/x64/setup-msys2.sh                          # the pinned CLANG64 packages
runtime/win/x64/scarletnx/build-scarletnx.sh <snx>      # ScarletNX at its pin, with our patch
runtime/win/fetch-zlib.sh <zlib>                        # the two zlibs
runtime/win/fetch-winsparkle.sh
sh runtime/win/x64/build-x64.sh runtime <snx> <zlib> out/win-x64 game   # and game-portable
runtime/win/x64/collect-dlls.sh "out/win-x64-portable/PvZ2 Reflourished x64.exe" out/win/x64-runtime
```

`runtime/win/x64/msys2-clang64.txt` pins every CLANG64 package the build uses, dependencies
included, to the versions the release was tested with: the compiler, the libc++ linked into the
program and `libwinpthread-1.dll` beside it come from them, so a new version is a deliberate change,
tested on a PC first. `collect-dlls.sh` follows the program's imports into `/clang64/bin` and stops
when the set differs from the one `runtime/win/licenses/x64` covers.

The release workflow (`.github/workflows/build.yml`, docs/RELEASING.md) does all of this: a
macOS job builds the ARM64 programs, a `windows-2025` job the x86-64 ones, the setup (Inno Setup
7.1.1, checked against its release's sha256) and both zips, and a last job attaches them to the
release and signs the Windows update feed.
