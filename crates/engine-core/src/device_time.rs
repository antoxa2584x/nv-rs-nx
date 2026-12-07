//! `NV_SETUP_TIME=1` (a measuring aid, not exe behaviour; port-added): the time this thread spends in the device
//! calls the typed draw code makes through `real_threads`' writer (`device_typed`, `device_words`), and how many.
//! `engine_typed`'s set-up timing prints it with its own lines: what a device call costs against the set-ups
//! around it.

use std::cell::Cell;
use std::sync::OnceLock;

/// Whether the measuring is on (`NV_SETUP_TIME=1`), read once.
#[inline(always)]
pub fn on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var("NV_SETUP_TIME").is_ok_and(|v| v.trim() == "1"))
}

/// A clock reading in [`ticks_per_second`] units, never 0: on the Switch the CPU's counter register (one
/// instruction, 19.2 MHz), elsewhere nanoseconds since the first reading.
#[inline(always)]
pub fn ticks() -> u64 {
    #[cfg(all(target_os = "horizon", target_arch = "aarch64"))]
    {
        let t: u64;
        // SAFETY: reads the system counter, which Horizon lets user code read.
        unsafe { std::arch::asm!("mrs {}, cntpct_el0", out(reg) t, options(nomem, nostack)) };
        t
    }
    #[cfg(not(all(target_os = "horizon", target_arch = "aarch64")))]
    {
        static FIRST: OnceLock<std::time::Instant> = OnceLock::new();
        FIRST.get_or_init(std::time::Instant::now).elapsed().as_nanos() as u64 + 1
    }
}

/// [`ticks`]' units a second.
pub fn ticks_per_second() -> f64 {
    if cfg!(all(target_os = "horizon", target_arch = "aarch64")) {
        19_200_000.0
    } else {
        1e9
    }
}

thread_local! {
    /// The device calls measured since the last [`take`], and their ticks.
    static CALLS: Cell<(u64, u64)> = const { Cell::new((0, 0)) };
    /// How deep this thread is in measured calls (a device call inside another counts once).
    static DEPTH: Cell<u32> = const { Cell::new(0) };
}

/// One device call's measuring: its time from [`Timer::start`] until it is dropped. Nothing with the
/// measuring off.
pub struct Timer(u64);

impl Timer {
    #[inline(always)]
    pub fn start() -> Timer {
        if !on() {
            return Timer(0);
        }
        let outer = DEPTH.with(|d| {
            let n = d.get();
            d.set(n + 1);
            n == 0
        });
        Timer(if outer { ticks() } else { u64::MAX })
    }
}

impl Drop for Timer {
    #[inline(always)]
    fn drop(&mut self) {
        if self.0 == 0 {
            return;
        }
        DEPTH.with(|d| d.set(d.get() - 1));
        if self.0 == u64::MAX {
            return;
        }
        let took = ticks().wrapping_sub(self.0);
        CALLS.with(|c| {
            let (n, t) = c.get();
            c.set((n + 1, t + took));
        });
    }
}

/// The calls and ticks since the last call, which starts the count again.
pub fn take() -> (u64, u64) {
    CALLS.with(|c| c.replace((0, 0)))
}
