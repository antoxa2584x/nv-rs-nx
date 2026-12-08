# nv-rs on the Nintendo Switch (homebrew NRO)

Experimental, and playable: about 25 to 40 frames a second indoors and 15 to 20 in the open on a
console (0.1, 2026-12-07). nv-rs builds as a Switch homebrew program (`nv-rs.nro`) with
devkitPro's devkitA64 and libnx, and Mesa's NVK linked in as its Vulkan driver, the way other
Switch homebrew ports of PC games draw (nfsmw-nx). It is run from the homebrew menu with title
takeover. Your own copy of the game is needed, as on every system ([LEGAL.md](../LEGAL.md)).

## What works, what does not yet

| | Part | State |
| :---: | --- | --- |
| ✅ | Rust's standard library on Horizon | threads, locks, thread-locals, files on the SD card, time; checked in Eden |
| ✅ | Guest memory | the 4 GB window reserved, backed in 2 MiB pieces of heap memory as it is committed (`crates/engine-core/src/mem.rs`, `mod host` for horizon) |
| ✅ | The game's clock | the system tick (`crates/engine-core/src/engine.rs`) |
| ✅ | The window | the screen, libnx's default window, 1280x720 (`crates/engine-platform/src/d3d9real/nx_window.rs`) |
| ✅ | Drawing | wgpu's Vulkan on NVK through `VK_NN_vi_surface` (vendor/wgpu-hal): the loading screen and the main menu at 60 fps on a console. Render pipelines are made whole: NVK's pipeline libraries drew nothing there (`NV_WGPU_LIBRARIES=on` in env.txt tries them). `NVRS_SWITCH_SCREEN_TEST=1` shows a screen test before the game (`switch/nx_screen_test.c`, `crates/d3d9-wgpu/src/screen_test.rs`) |
| ✅ | Controllers | handheld, or player 1's Pro Controller or pair of Joy-Con, as the game's Xbox pad (`crates/engine-platform/src/xinput/horizon.rs`, `switch/nx_pad.c`), with HD rumble; played on a console, the menus showing the pad's buttons |
| 🟨 | Typing | the system's keyboard comes up where the game asks for text: the name at Doc Mitchell's, mods' text boxes, the console (`crates/host/src/switch_keyboard.rs`); not yet tried on a console |
| 🟨 | Sound | the game's mixer into libnx's audout, 48 kHz stereo (`crates/ds-mix/src/sound_out.rs`, `switch/nx_audio.c`); not yet tried on a console |
| ✅ | Clocks and the log for console tests | the docked rates in both modes by default, kept and given back (`nx_switch.c`); system, status every 10 s, crash and panic backtraces |
| 🟨 | Speed on a console | played from Goodsprings: the main thread's world draw is the limit ("Speed" below) |

## What you need

- Linux or WSL2 with devkitPro: devkitA64, libnx and the portlibs NVK links against:

  ```sh
  sudo dkp-pacman -S switch-dev switch-zlib switch-libzstd switch-libexpat
  ```

- Mesa's NVK built for Horizon as a static library: the folder holding its `libvulkan.a`. There is
  no prebuilt release; it is built from [danfromtico/mesa-switch](https://github.com/danfromtico/mesa-switch)
  as nfsmw-nx's `docs/mesa.md` explains.
- The `nx` Rust toolchain: once, `switch/make-toolchain.sh` (below says why).

## Building

```sh
switch/make-toolchain.sh        # once
NVRS_SWITCH_NVK_LIB=/path/to/folder/with/libvulkan.a switch/build.sh [play|play-fast|release]
```

It writes `target/switch/nv-rs.nro`. A 256x256 JPEG at `switch/icon.jpg` becomes its icon in the
homebrew menu (none is distributed). The build needs as much memory as the other systems' (several
GB a compiler: `CARGO_BUILD_JOBS` limits them).

## Installing and running

You need a Switch running Atmosphère with the homebrew menu, and your own copy of Fallout: New
Vegas for Windows whose `FalloutNV.exe` is version 1.4.0.525 (the Steam release's; `logs/game.log`
names the version it found).

1. Copy the game's folder from your PC (the one holding `Data` and `FalloutNV.exe`, with the DLCs'
   files in `Data` if you have them) to the SD card as `switch/FalloutNV`, so that
   `sdmc:/switch/FalloutNV/FalloutNV.exe` exists (about 10 GB with the DLCs).
2. Copy `nv-rs.nro` to `sdmc:/switch/nv-rs/nv-rs.nro`.
3. Start a game holding **R** (title takeover) and pick **Fallout: New Vegas** in the homebrew
   menu. As an applet (from the album) it gets about 400 MB, too little for the game.

```
sdmc:/switch/nv-rs/nv-rs.nro
sdmc:/switch/FalloutNV/           your installation: the folder holding Data and FalloutNV.exe 1.4.0.525
```

A HOME menu icon instead of step 3: the releases' forwarder (`nv-rs-*-forwarder-019aebcde7c20000.nsp`),
installed as any homebrew NSP is (DBI, Goldleaf or Tinfoil, with signature patches), starts
`sdmc:/switch/nv-rs/nv-rs.nro` as a full application without title takeover. The NRO still goes
where step 2 puts it.

Started from the forwarder, nv-rs gets the fourth CPU core: at its first start it writes the
forwarder's NPDM with core 3 allowed to `sdmc:/atmosphere/contents/019AEBCDE7C20000/exefs/main.npdm`
(Atmosphère's file replacement), and from the second start on the process has all four
(`logs/game.log`: "cores: the process has 0xF"). Then the game's thread has core 0 to itself,
and the sound thread runs on core 3 (env.txt's `NVRS_SWITCH_FOUR_CORES` and the others below).
Measured on a console (2026-12-08): no change in frame rate, the main thread's own work is the
limit; with the submit and finishing threads on core 3 too, they starved there. Title takeover keeps three cores. Should the forwarder no longer start,
delete that `main.npdm`: the forwarder is back as it was installed.

The first start makes the shader cache (`machine/wgpu-cache`): the loading screens and the first
minutes take longer, and a few hitches show while new shaders are first met; later starts read it.
The main menu has no Quit on the Switch: close the game from the HOME menu (save first).

nv-rs writes only into `sdmc:/switch/nv-rs`: its log in `logs/game.log` (the one before in
`game.old.log`), the saves, `Fallout.ini` and `FalloutPrefs.ini` in
`game/Documents/My Games/FalloutNV`, reports in `reports`, caches in `machine`. To move saves from a
PC, copy them into `game/Documents/My Games/FalloutNV/Saves`.

### Speed

The CPU limits the game, the main thread most (the world's draw set-up is a third of it); the GPU
has room. What the console runs with by default (each can be turned off in env.txt):

| Setting | Default on the Switch | |
| --- | --- | --- |
| `NV_NATIVE_DRAW` | `1` | the world's draw made natively for the renderer, not through Direct3D 9 calls |
| `NV_WGPU_SORT_DRAWS` | `1` | the render thread sorts and merges draws |
| `NV_D3D9_HDR_WATCH` | `off` | no read-back of the HDR targets (a diagnostic) |
| `NV_SETUP_CACHE` | `1` | the shadow light shader's matrices kept between an object's passes (`crates/engine-typed/src/shader/setup_cache.rs`; `check` compares them with the work) |
| `NV_WGPU_ANISOTROPY` | `16` | anisotropic filtering on the world's textures, as a driver forces it (the game asks for it on few) |
| `NV_SETUP_TIME` | off | `1`: the world draw's time by phase in the log every 5 s (a measuring aid) |

`game/Documents/My Games/FalloutNV/Fallout.ini` and `FalloutPrefs.ini` hold the game's own
settings (made at the first start). What was played with: `uGridsToLoad=3` in `[General]` of
Fallout.ini (5, the default, loads more of the world around you, slower in the open); in
FalloutPrefs.ini's `[Display]` the GPU's settings can stay high (`iMaxAnisotropy=16`,
`iShadowMapResolution=1024`, `bDoDepthOfField=1`, and in `[Water]` `bUseWaterRefractions=1`,
`bUseWaterDepth=1`, `bUseWaterDisplacements=1`; water reflections draw the world twice:
`bUseWaterReflections=0`), and `iTexMipMapSkip=1` (Medium textures) leaves more memory. The new
lighting is `[nv-rs Display]` in Fallout.ini: `bAmbientOcclusion=1` and `bSunShadows=1` cost the GPU
and the render thread, not the main thread.

### env.txt: settings

`sdmc:/switch/nv-rs/env.txt`, one `NAME=VALUE` a line (`#` starts a comment), is read at the start
and works as a shell's environment does elsewhere: any `NV_` switch (`crates/host/src/fixes.rs`),
`NV_D3D9=none` to run without drawing, and the Switch's own:

| Setting | Default | |
| --- | --- | --- |
| `NVRS_SWITCH_BOOST` | `1` | the docked rates in both modes: CPU 1785, GPU 768, memory 1600 MHz (`0`: the system's clocks) |
| `NVRS_SWITCH_BOOST_DOCKED_ONLY` | `0` | `1`: boost while docked only; handheld keeps the system's clocks |
| `NVRS_SWITCH_CPU_MHZ`, `NVRS_SWITCH_GPU_MHZ`, `NVRS_SWITCH_MEM_MHZ` | | other rates: the closest the hardware lists, never above (at most 1785 / 921.6 / 1600) |
| `NVRS_SWITCH_CLOCK_FORCE` | `0` | `1`: set the clocks even with sys-clk or Horizon OC running (otherwise their profile decides) |
| `NVRS_SWITCH_STATUS_SECONDS` | `10` | the log's status line every so many seconds (`0`: none) |
| `NVRS_SWITCH_FOUR_CORES` | `1` | started from the forwarder: its four-core NPDM written (`0`: removed, if it is the one nv-rs wrote; three cores from its next start) |
| `NVRS_SWITCH_FORWARDER_ID` | `019AEBCDE7C20000` | the forwarder's program id (empty: never written) |
| `NVRS_SWITCH_GAME_CORE` | `0` with four cores, `-1` with three | the game's thread alone on that core, the other threads kept off it (`-1`: shared) |
| `NVRS_SWITCH_THREAD_CORES` | with four cores `nv sound out=0x8` | threads' cores by name, `NAME_PREFIX=MASK,...` (bits 0-3 the cores) |
| `NVRS_SWITCH_BUTTONS` | letters | the face buttons by their letters (A confirms, B backs out); `position`: by position, as an Xbox pad's (B, the bottom one, confirms) |

### Controls

The game plays as with an Xbox pad, the face buttons by their letters: A is the pad's A, B its B,
X its X, Y its Y (the game's on-screen buttons are the Xbox pad's letters); L and R the shoulder
buttons, ZL and ZR the triggers, Minus Back, Plus Start. **Minus held and the right stick clicked** opens and closes the console. Where the game asks
for text (the character's name, a mod's text box, a console command) the system's keyboard comes
up; closing it with B leaves the text box to the pad, and Y brings the keyboard back (in the
console too, where B on the keyboard closes the console).

The clocks (`nx_switch.c`, ported from the FH2 and FlatOut 2 ports) are put back after the system
resets them (dock, undock, sleep, HOME), never lower a rate something else raised, are given up to
another tool that keeps resetting them, and go back to what they were when nv-rs ends or crashes.
Boosted handheld means more heat and battery.

### What the log says

`logs/game.log` starts with the system (firmware, Atmosphère, whether it runs as an application
with title takeover or as an applet, docked or handheld, the memory the program has) and the
clocks set, then the game's own lines, and a status line every 10 s (memory used, clocks, mode).
A Rust panic is followed by a backtrace; a crash (a bad access in any thread) writes the fault, the
registers and a backtrace, gives the clocks back and ends the program. The backtraces are offsets
into `target/switch/nv-rs.elf`, the program with its symbols, which the build keeps beside the
NRO: `aarch64-none-elf-addr2line -f -C -e nv-rs.elf 0xOFFSET` names the function.

## How the build works, and why

- **The target** (`aarch64-nintendo-switch-newlib.json`): AArch64, `target_os = "horizon"` and
  newlib, as Rust's own Nintendo 3DS target, linked by devkitA64's gcc with libnx's
  `switch.specs`. Rust's standard library is built from source for it (`-Zbuild-std`, allowed on
  the pinned compiler with `RUSTC_BOOTSTRAP=1`).
- **The `nx` toolchain** (`make-toolchain.sh`): the pinned compiler with two changes to its
  standard library's source, for horizon only: `set_perm_nofollow` calls `chmod` (1.99.1 calls
  `fchmodat(AT_FDCWD, ...)`, which newlib on the Switch lacks), and its `libc` gets the Switch's
  newlib types (`patch_libc.py`; measured with devkitA64's gcc: `struct stat` is 104 bytes with
  64-bit `blksize_t` and `blkcnt_t`, where libc had 32-bit ones and `stat` wrote past the end of
  Rust's).
- **The link**: native libraries are not added by rustc (`-Zlink-native-libraries=no`): libc's
  `-lc` would come before libnx, which has its own `fcntl`. The viewer's `build.rs` links
  `nx_shim.c`, then NVK and its libraries, then libnx, as a devkitPro program links.
- **`nx_shim.c`**: what std and Mesa need that the C library lacks (`getrandom`, `sysconf`, libelf
  stubs for NVK's unused CUBIN reader), the program's output into the log file, and the thread
  pointer: LLVM reads Rust's thread-locals through `TPIDR_EL0`, which libnx leaves at 0 (devkitA64's
  gcc reads it through libnx's `__aarch64_read_tp`), so the shim sets `TPIDR_EL0` to libnx's
  thread pointer in every thread before Rust code runs (main by a constructor, the others by
  wrapping `pthread_create`). Without it every thread-local lands near address 0.
- **Vendored crates** ([vendor/README.md](../vendor/README.md)): `libc` (the same newlib types,
  and two open flags), `wgpu` and `wgpu-core` (Vulkan allowed on horizon) and `wgpu-hal` (Vulkan
  linked, not loaded; the `VK_NN_vi_surface` surface).
- **getrandom 0.4** (zip's) has no source on horizon: the program gives it libnx's
  (`viewer/src/switch.rs`, `--cfg getrandom_backend="custom"`).
