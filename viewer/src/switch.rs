//! The Switch (Horizon) NRO's start: what play.sh does before it starts the program on Linux, done
//! by the program itself, as the homebrew menu starts it with no arguments and no terminal.
//!
//! - nv-rs's own folder is `/switch/nv-rs` on the SD card (libnx takes a path without a device as
//!   the SD card's), laid out as play.sh lays out `~/.local/share/nv-rs`: the `game` profile's
//!   Documents (saves, FalloutPrefs.ini), `logs`, `reports`, `machine`. `XDG_DATA_HOME` is `/switch`,
//!   so the engine's own look for that folder finds it.
//! - The game is the installation copied to `/switch/FalloutNV` (the folder holding `Data` and
//!   `FalloutNV.exe`), unless the program was given another.
//! - The program's output goes to `logs/game.log` (the one before kept as `game.old.log`).
//! - The play run's variables, as play.sh exports them (`NV_SETTINGS` makes it a play run: the
//!   play defaults, drawing on Vulkan), each only where the environment does not set it already.
//!   `env.txt` in nv-rs's folder sets variables first ([`read_env_file`]).

use std::ffi::{c_char, c_void, CString, OsString};

/// nv-rs's own folder on the SD card.
const OWN: &str = "/switch/nv-rs";
/// The game's installation, copied to the SD card by the player: outside nv-rs's own folder, as a
/// PC's installation is (nv-rs never writes into it; its own `game` profile folder is in [`OWN`]).
const GAME: &str = "/switch/FalloutNV";
/// The profile, as play.sh's plain play.
const PROFILE: &str = "game";

extern "C" {
    /// switch/nx_shim.c: standard output and error into the file `path` from now on.
    fn nx_log_to(path: *const c_char) -> i32;
    /// libnx: bytes from the system's CSPRNG.
    fn randomGet(buf: *mut c_void, len: usize);
    /// switch/nx_switch.c: the system in the log, the clocks (env.txt's NVRS_SWITCH_*), the
    /// status line, the crash report.
    fn nx_switch_start();
    /// switch/nx_switch.c: the caller's backtrace into the log, as offsets into nv-rs.elf.
    fn nx_log_backtrace();
}

/// getrandom 0.4's source on the Switch (built with `--cfg getrandom_backend="custom"`): libnx's.
///
/// # Safety
/// `dest` is `len` writable bytes (getrandom's contract).
#[no_mangle]
unsafe extern "Rust" fn __getrandom_v03_custom(
    dest: *mut u8,
    len: usize,
) -> Result<(), getrandom::Error> {
    randomGet(dest.cast(), len);
    Ok(())
}

/// Sets `name` to `value` unless the environment has it.
fn default_var(name: &str, value: &str) {
    if std::env::var_os(name).is_none() {
        std::env::set_var(name, value);
    }
}

/// The variables `env.txt` in nv-rs's folder sets, one `NAME=VALUE` a line (blank lines and lines
/// starting with `#` skipped): the Switch's way to give the program what a shell's environment
/// gives it elsewhere (a fix switched off, `NV_D3D9=none` to run without drawing). Said in the log.
fn read_env_file() {
    let Ok(text) = std::fs::read_to_string(format!("{OWN}/env.txt")) else {
        return;
    };
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        match line.split_once('=') {
            Some((name, value)) if !name.trim().is_empty() => {
                eprintln!("env.txt: {}={}", name.trim(), value.trim());
                std::env::set_var(name.trim(), value.trim());
            }
            _ => eprintln!("env.txt: not NAME=VALUE, skipped: {line}"),
        }
    }
}

/// Makes nv-rs's folders, sends the output to the log, sets the play run's variables and enters
/// nv-rs's folder. Run first, before any other thread.
pub fn prepare() {
    let documents = format!("{OWN}/{PROFILE}/Documents/My Games/FalloutNV");
    let saves = format!("{documents}/Saves");
    for dir in [
        saves.as_str(),
        &format!("{OWN}/logs"),
        &format!("{OWN}/reports"),
        &format!("{OWN}/machine"),
    ] {
        let _ = std::fs::create_dir_all(dir);
    }
    let log = format!("{OWN}/logs/game.log");
    // The SD card's file system renames onto no existing file: the older log goes first.
    let old = format!("{OWN}/logs/game.old.log");
    let _ = std::fs::remove_file(&old);
    let _ = std::fs::rename(&log, &old);
    if let Ok(path) = CString::new(log.as_str()) {
        // SAFETY: a C string that lives through the call; the shim keeps its own FILE.
        unsafe { nx_log_to(path.as_ptr()) };
    }
    eprintln!("nv-rs on the Switch: own folder {OWN}, game {GAME}, log {log}");
    read_env_file();
    // SAFETY: once, on the main thread, before the program's other threads.
    unsafe { nx_switch_start() };
    // A panic's message as everywhere, then where it happened: the log is all a console run leaves.
    let said = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        said(info);
        // SAFETY: writes the calling thread's frame records to the log.
        unsafe { nx_log_backtrace() };
    }));
    default_var("HOME", OWN);
    default_var("XDG_DATA_HOME", "/switch");
    default_var("NV_RS_PROFILE", PROFILE);
    default_var("NV_SOUND", "out");
    default_var("NV_SAVE_OUT", &saves);
    default_var("NV_PREFS_OUT", &format!("{documents}/FalloutPrefs.ini"));
    default_var("NV_REPORT_DIR", &format!("{OWN}/reports"));
    default_var("NV_REPORT_LOG", &log);
    default_var("NV_WGPU_CACHE", &format!("{OWN}/machine/wgpu-cache"));
    default_var("NV_D3DX_CACHE", &format!("{OWN}/machine/d3dx-cache"));
    default_var("NV_SETTINGS", &format!("{OWN}/settings.ini"));
    // The console's speed settings, measured in play on a Switch (2026-12-07; README.md, "Speed"); env.txt turns
    // each off: the world's draw made natively (`NV_NATIVE_DRAW=0`), the render thread's draws sorted and merged
    // (`NV_WGPU_SORT_DRAWS=0`), no HDR watch (`NV_D3D9_HDR_WATCH=on`), the shadow light shader's matrices kept
    // between passes (`NV_SETUP_CACHE=0`), and anisotropic filtering on the world's textures, which the GPU has
    // room for (`NV_WGPU_ANISOTROPY=0`).
    default_var("NV_NATIVE_DRAW", "1");
    default_var("NV_WGPU_SORT_DRAWS", "1");
    default_var("NV_D3D9_HDR_WATCH", "off");
    default_var("NV_SETUP_CACHE", "1");
    default_var("NV_WGPU_ANISOTROPY", "16");
    if let Err(e) = std::env::set_current_dir(OWN) {
        eprintln!("nv-rs: could not enter {OWN}: {e}");
    }
}

/// The command line, with the game's folder [`GAME`] when it names none (the homebrew menu gives
/// no arguments).
pub fn with_default_game(mut raw: Vec<OsString>) -> Vec<OsString> {
    if raw.iter().all(|a| a.to_string_lossy().starts_with('-')) {
        raw.insert(0, OsString::from(GAME));
    }
    raw
}
