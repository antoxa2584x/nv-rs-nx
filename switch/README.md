# nv-rs on the Nintendo Switch (homebrew NRO)

Experimental, and not yet playable. nv-rs builds as a Switch homebrew program (`nv-rs.nro`) with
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
| 🟨 | Controllers | handheld, or player 1's Pro Controller or pair of Joy-Con, as the game's Xbox pad (`crates/engine-platform/src/xinput/horizon.rs`, `switch/nx_pad.c`), with HD rumble; not yet tried on a console |
| 🟨 | Typing | the system's keyboard comes up where the game asks for text: the name at Doc Mitchell's, mods' text boxes, the console (`crates/host/src/switch_keyboard.rs`); not yet tried on a console |
| 🟨 | Sound | the game's mixer into libnx's audout, 48 kHz stereo (`crates/ds-mix/src/sound_out.rs`, `switch/nx_audio.c`); not yet tried on a console |
| ✅ | Clocks and the log for console tests | the docked rates in both modes by default, kept and given back (`nx_switch.c`); system, status every 10 s, crash and panic backtraces |
| ⬜ | Memory and speed on a console | not measured |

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

## Running

```
sdmc:/switch/nv-rs/nv-rs.nro
sdmc:/switch/FalloutNV/           your installation: the folder holding Data and FalloutNV.exe 1.4.0.525
```

Start it with **title takeover** (hold R while starting a game, then pick nv-rs in the homebrew
menu): as an applet it gets about 400 MB, too little for the game. nv-rs writes only into
`sdmc:/switch/nv-rs`: its log in `logs/game.log` (the one before in `game.old.log`), the saves and
`FalloutPrefs.ini` in `game/Documents/My Games/FalloutNV`, reports in `reports`.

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
