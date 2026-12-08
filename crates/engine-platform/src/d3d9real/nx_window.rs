//! The game's window on the Switch (Horizon, through libnx): the window layer of `super` (ADR-0008)
//! as `win32.rs` is Windows' and `winit_window.rs` Linux's and macOS's. The Switch has one screen
//! and no window system: every window the game makes, top-level or child, is that screen, libnx's
//! default window (`nwindowGetDefault`), made known to the drawing side under the id `super`
//! keeps for it (`d3d9_wgpu::register_window`). wgpu makes its surface on it through
//! `VK_NN_vi_surface` (vendor/wgpu-hal's `create_surface_from_nwindow`): the window is handed over
//! as an Orbital window handle, raw-window-handle's bare window pointer, as it has no Horizon one.
//!
//! What differs from the other layers, and why:
//! - The screen is 1280x720 at 60 Hz in both modes: the system scales it to the television when
//!   docked. It is the one monitor the machine table describes ([`monitors`]).
//! - The game's title and its `SetWindowPos` reach nothing: there is no frame and nowhere to move.
//! - The program's main thread runs libnx's applet loop ([`run_on_main_thread`]), so that the
//!   HOME menu and the system's request to close reach the program: closing ends the run as the
//!   window's close button does elsewhere ([`super::window_closed`]).
//! - No keyboard or mouse: the controllers come through the XInput layer (`xinput/horizon.rs`), and
//!   the system's keyboard where the game asks for text (the host's `switch_keyboard`).

use super::*;
use raw_window_handle::{
    DisplayHandle, HandleError, HasDisplayHandle, HasWindowHandle, OrbitalDisplayHandle,
    OrbitalWindowHandle, RawDisplayHandle, RawWindowHandle, WindowHandle,
};
use std::ffi::c_void;
use std::ptr::NonNull;
use std::sync::atomic::{AtomicIsize, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::Duration;

extern "C" {
    /// libnx: the application's default window (the screen), made at start.
    fn nwindowGetDefault() -> *mut c_void;
    /// libnx: whether a window is usable.
    fn nwindowIsValid(window: *mut c_void) -> bool;
    /// libnx: the window's buffers' size (only before its first swap chain).
    fn nwindowSetDimensions(window: *mut c_void, width: u32, height: u32) -> u32;
    /// libnx: handles the applet's messages (HOME, sleep, focus); false once the system asks the
    /// program to close.
    fn appletMainLoop() -> bool;
    /// libnx: a thread's priority (0 highest, 0x3F lowest).
    fn svcSetThreadPriority(handle: u32, priority: u32) -> u32;
}

/// The kernel's name for the calling thread (`CUR_THREAD_HANDLE`).
const CURRENT_THREAD: u32 = 0xFFFF_8000;
/// The main thread's priority once the game runs: above the game's threads (libnx's default 0x2C).
const MAIN_PRIORITY: u32 = 0x28;

/// The screen's size in real pixels, the default window's buffers.
const SCREEN: (u32, u32) = (1280, 720);
/// The screen's refresh rate in thousandths of a hertz.
const REFRESH_MILLIHERTZ: u32 = 60_000;

/// The screen as the drawing side reads a window: its handles, size, never minimised, 60 Hz.
struct Screen;

impl HasWindowHandle for Screen {
    fn window_handle(&self) -> Result<WindowHandle<'_>, HandleError> {
        // SAFETY: libnx's default window lives for the whole run.
        let window = NonNull::new(unsafe { nwindowGetDefault() }).ok_or(HandleError::Unavailable)?;
        let raw = RawWindowHandle::Orbital(OrbitalWindowHandle::new(window));
        // SAFETY: the window outlives every borrow of its handle (it lives for the run).
        Ok(unsafe { WindowHandle::borrow_raw(raw) })
    }
}

impl HasDisplayHandle for Screen {
    fn display_handle(&self) -> Result<DisplayHandle<'_>, HandleError> {
        let raw = RawDisplayHandle::Orbital(OrbitalDisplayHandle::new());
        // SAFETY: a display handle with nothing in it.
        Ok(unsafe { DisplayHandle::borrow_raw(raw) })
    }
}

impl d3d9_wgpu::GameWindow for Screen {
    fn client_size(&self) -> Option<(u32, u32)> {
        Some(SCREEN)
    }

    fn minimised(&self) -> bool {
        false
    }

    fn refresh_millihertz(&self) -> Option<u32> {
        Some(REFRESH_MILLIHERTZ)
    }
}

/// The one screen every window is. The default window is given its size here, before the drawing
/// side makes a surface on it: libnx takes dimensions only before the window's first swap chain
/// (nfsmw-nx's Switch presenter does the same); without them the console runs drew and presented
/// but showed nothing.
fn screen() -> Arc<dyn d3d9_wgpu::GameWindow> {
    static SCREEN_WINDOW: OnceLock<Arc<Screen>> = OnceLock::new();
    Arc::clone(SCREEN_WINDOW.get_or_init(|| {
        // SAFETY: libnx's default window, made at start, lives for the run.
        unsafe {
            let window = nwindowGetDefault();
            let valid = !window.is_null() && nwindowIsValid(window);
            let r = if valid { nwindowSetDimensions(window, SCREEN.0, SCREEN.1) } else { u32::MAX };
            eprintln!(
                "NV_D3D9={}: the screen: libnx's default window {}, {}x{} set ({})",
                tag(),
                if valid { "valid" } else { "MISSING" },
                SCREEN.0,
                SCREEN.1,
                if r == 0 { "done".to_string() } else { format!("refused: {r:#x}") }
            );
        }
        // The frame-rate counter on by default on the Switch (env.txt's NVRS_SWITCH_FPS=0 hides
        // it): there is no F11 to press, and it is drawn by nv-rs itself into each frame just
        // before its present, so a counter on a black screen says the frames reach the screen
        // and the game's picture is what is black.
        let fps = std::env::var("NVRS_SWITCH_FPS").map_or(true, |v| v.trim() != "0");
        d3d9_wgpu::frame_rate::show(fps);
        eprintln!(
            "NV_D3D9={}: the frame-rate counter {} (NVRS_SWITCH_FPS)",
            tag(),
            if fps { "shows" } else { "is hidden" }
        );
        // env.txt's NVRS_SWITCH_SCREEN_TEST=1: after switch/nx_screen_test.c's Vulkan phases,
        // wgpu's own on the screen, before the game's device is made on it.
        if std::env::var("NVRS_SWITCH_SCREEN_TEST").is_ok_and(|v| v.trim() == "1") {
            d3d9_wgpu::screen_test(Arc::new(Screen));
        }
        Arc::new(Screen)
    })) as Arc<dyn d3d9_wgpu::GameWindow>
}

/// Each window's top-level window (its own for a top-level window), by the id `super` keeps.
fn tops() -> std::sync::MutexGuard<'static, HashMap<RealWindow, RealWindow>> {
    static TOPS: OnceLock<Mutex<HashMap<RealWindow, RealWindow>>> = OnceLock::new();
    TOPS.get_or_init(Default::default)
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
}

/// The next window's id (never 0).
fn next_id() -> RealWindow {
    static NEXT: AtomicIsize = AtomicIsize::new(1);
    NEXT.fetch_add(1, Ordering::Relaxed)
}

/// The thread that answers the game's window requests: each window is the screen under an id of
/// its own, made known to the drawing side.
pub(super) fn window_thread() -> &'static std::sync::Mutex<std::sync::mpsc::Sender<Request>> {
    static THREAD: OnceLock<Mutex<std::sync::mpsc::Sender<Request>>> = OnceLock::new();
    THREAD.get_or_init(|| {
        let (tx, rx) = std::sync::mpsc::channel::<Request>();
        let spawned = std::thread::Builder::new()
            .name("nv-d3d9-window".into())
            .spawn(move || {
                for request in rx {
                    let id = next_id();
                    let top = if request.parent == 0 {
                        id
                    } else {
                        tops().get(&request.parent).copied().unwrap_or(request.parent)
                    };
                    tops().insert(id, top);
                    d3d9_wgpu::register_window(id, screen());
                    let _ = request.reply.send(id);
                }
            });
        if let Err(e) = spawned {
            eprintln!("NV_D3D9={}: the window thread could not start ({e}): the run ends", tag());
            crate::end_process(1);
        }
        Mutex::new(tx)
    })
}

/// The stack of the thread the game runs on ([`run_on_main_thread`]): a main thread's on Linux
/// and macOS (8 MB), as the other layers give it.
const GAME_STACK: usize = 8 << 20;

/// How often the main thread runs libnx's applet loop while the game runs.
const APPLET_EVERY: Duration = Duration::from_millis(16);

/// The status another thread asked the process to end with ([`exit_on_main_thread`]), for the
/// main thread's loop; `i32::MIN` while none.
static EXIT_ASKED: std::sync::atomic::AtomicI32 = std::sync::atomic::AtomicI32::new(i32::MIN);
/// Whether the main thread runs the applet loop ([`run_on_main_thread`]).
static MAIN_LOOP: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

thread_local! {
    /// Whether this thread is the program's main thread running the applet loop.
    static IS_MAIN: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// `crate::end_process` off the main thread: the main thread is asked to end the process with
/// `code` and the calling thread waits for it, never returning. libnx's exit takes the system's
/// services and the SD card's file system down under the threads still running, and the main
/// thread, inside the applet loop, faulted on them when another thread ended the process (the
/// console runs' crash reports at exit). False on the main thread or without the applet loop:
/// the caller ends the process itself.
pub(crate) fn exit_on_main_thread(code: i32) -> bool {
    if !MAIN_LOOP.load(Ordering::Acquire) || IS_MAIN.with(std::cell::Cell::get) {
        return false;
    }
    EXIT_ASKED.store(code, Ordering::Release);
    loop {
        std::thread::park();
    }
}

/// Runs `game` on a thread of its own and libnx's applet loop on the calling thread (the
/// program's main thread), so the HOME menu and the system's close request are handled while the
/// game runs. The process ends from the game's side, when `game` returns (status 0) or stops with
/// a panic (status 101), or here when the system asks the program to close (as a closed window
/// ends the run elsewhere); every end is made on this thread ([`exit_on_main_thread`]).
pub(super) fn run_on_main_thread(game: Box<dyn FnOnce() + Send>) -> ! {
    IS_MAIN.with(|m| m.set(true));
    MAIN_LOOP.store(true, Ordering::Release);
    let spawned = std::thread::Builder::new()
        .name("nv-game".into())
        .stack_size(GAME_STACK)
        .spawn(move || {
            // Its own core when nx_cores.c gives it one.
            qos::thread_started();
            let ended = std::panic::catch_unwind(std::panic::AssertUnwindSafe(game));
            crate::end_process(if ended.is_ok() { 0 } else { 101 })
        });
    if let Err(e) = spawned {
        eprintln!("nv-rs: the game's thread could not start ({e})");
        crate::end_process(1);
    }
    // This thread handles HOME and ends the process for the others: above the game's threads
    // (0x2C), as it sleeps nearly all the time. Only now, once the game's thread is made: a new
    // thread takes its spawner's priority, and the game's threads must stay at the default.
    // SAFETY: the current thread's own priority.
    unsafe { svcSetThreadPriority(CURRENT_THREAD, MAIN_PRIORITY) };
    // SAFETY: libnx's applet loop, on the main thread, as libnx expects it.
    while unsafe { appletMainLoop() } {
        let asked = EXIT_ASKED.load(Ordering::Acquire);
        if asked != i32::MIN {
            std::process::exit(asked);
        }
        std::thread::sleep(APPLET_EVERY);
    }
    super::window_closed()
}

/// The monitors for the machine table (`crate::machine_table::display`): the screen alone.
pub(super) fn monitors() -> Result<Vec<crate::machine_table::Monitor>, String> {
    Ok(vec![crate::machine_table::Monitor {
        size: SCREEN,
        scale: 1.0,
        refresh_millihertz: Some(REFRESH_MILLIHERTZ),
        modes: vec![crate::machine_table::Mode {
            width: SCREEN.0,
            height: SCREEN.1,
            bit_depth: 32,
            refresh_millihertz: REFRESH_MILLIHERTZ,
        }],
        primary: true,
    }])
}

/// The game's title: nowhere to show it on the Switch.
pub fn window_titled(_e: &mut Engine, _handle: u32, _title: &[u8]) {}

/// `SetWindowPos`: the window is the screen, nothing moves or is sized.
pub fn window_moved(_e: &mut Engine, _handle: u32, _rect: [i32; 4], _flags: u32) {}
