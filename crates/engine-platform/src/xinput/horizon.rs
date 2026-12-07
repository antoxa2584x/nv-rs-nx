//! The Switch's controllers (Horizon, through libnx's pad: switch/nx_pad.c): one player's
//! controls, the console's own Joy-Con in handheld mode or player 1's Pro Controller or pair of
//! Joy-Con, read together as one pad, the game's user 0. Its face buttons go by their letters, as
//! Switch games read them: A is the game's A (the right button confirms), B its B, X its X, Y its
//! Y; Minus is Back and Plus Start; ZL and ZR are the triggers, fully pressed or not at all.
//! env.txt's `NVRS_SWITCH_BUTTONS=position` reads them by position instead, as every other system's
//! pads ([`layout`](super::layout)): B (the bottom one) the game's A, A its B, Y its X, X its Y.
//! The rumble is the controls' HD rumble.
//!
//! The pad is always connected, nothing held while no controls are (Joy-Con taken off): a console
//! always has its controls. The game decides once, as its interface starts, between the pad's
//! buttons and the keys in its menus (`_Has360Controller`, `&xbox;`), and a pad not yet reported
//! then left the menus on the keys ("E) Exit") for the whole run; nor does a pad that goes away
//! bring up the game's "controller disconnected" message.
//!
//! The console has no key to open it: Minus held and the right stick clicked toggles it (a tap of
//! its key, `~`: [`crate::d3d9real::tap_key`]). So that the combination is not also Back, Minus
//! reaches the game only when let go within [`HOLD_BACK`] (as a press of [`TAP`]) or once held
//! longer.

use super::chain::PadList;
use super::layout::Controls;
use super::{ERROR_DEVICE_NOT_CONNECTED, ERROR_SUCCESS};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

/// switch/nx_pad.c's reading of the controls.
#[repr(C)]
#[derive(Default)]
struct NxPad {
    buttons: u64,
    left_x: i32,
    left_y: i32,
    right_x: i32,
    right_y: i32,
    connected: bool,
}

#[cfg(target_os = "horizon")]
extern "C" {
    /// switch/nx_pad.c: one reading of the controls.
    fn nx_pad_read(out: *mut NxPad);
    /// switch/nx_pad.c: XInput's two motor speeds as HD rumble; false when no pad can rumble.
    fn nx_pad_rumble(left: u16, right: u16) -> bool;
    /// switch/nx_pad.c: the controls set up, waited for up to a second; whether connected.
    fn nx_pad_start_wait() -> bool;
}

// The tests run on the other systems: no controls there.
#[cfg(not(target_os = "horizon"))]
unsafe fn nx_pad_read(_: *mut NxPad) {}
#[cfg(not(target_os = "horizon"))]
unsafe fn nx_pad_rumble(_: u16, _: u16) -> bool {
    false
}
#[cfg(not(target_os = "horizon"))]
unsafe fn nx_pad_start_wait() -> bool {
    false
}

/// libnx's `HidNpadButton` bits (services/hid.h).
pub mod npad {
    pub const A: u64 = 1 << 0;
    pub const B: u64 = 1 << 1;
    pub const X: u64 = 1 << 2;
    pub const Y: u64 = 1 << 3;
    pub const STICK_L: u64 = 1 << 4;
    pub const STICK_R: u64 = 1 << 5;
    pub const L: u64 = 1 << 6;
    pub const R: u64 = 1 << 7;
    pub const ZL: u64 = 1 << 8;
    pub const ZR: u64 = 1 << 9;
    pub const PLUS: u64 = 1 << 10;
    pub const MINUS: u64 = 1 << 11;
    pub const LEFT: u64 = 1 << 12;
    pub const UP: u64 = 1 << 13;
    pub const RIGHT: u64 = 1 << 14;
    pub const DOWN: u64 = 1 << 15;
}

/// How long Minus is held back from the game, waiting for the right stick's click.
pub const HOLD_BACK: Duration = Duration::from_millis(400);
/// How long a short press of Minus, held back, reaches the game when let go: a few of its reads.
pub const TAP: Duration = Duration::from_millis(100);

/// The buttons last read (libnx's bits, as held, before the console combination took any).
static BUTTONS: AtomicU64 = AtomicU64::new(0);
/// The buttons last read, libnx's bits ([`npad`]).
pub fn buttons() -> u64 {
    BUTTONS.load(Ordering::Relaxed)
}

/// A stick's axis (libnx: -32767 to 32767) as XInput's.
fn axis(v: i32) -> i16 {
    v.clamp(i32::from(i16::MIN), i32::from(i16::MAX)) as i16
}

/// The controls in `buttons` (libnx's bits) and the sticks as XInput reads them; with `labels`
/// the face buttons by their letters, otherwise by position.
fn controls(buttons: u64, sticks: [i32; 4], labels: bool) -> Controls {
    let on = |bit: u64| buttons & bit != 0;
    let (south, east, west, north) = if labels {
        (on(npad::A), on(npad::B), on(npad::X), on(npad::Y))
    } else {
        (on(npad::B), on(npad::A), on(npad::Y), on(npad::X))
    };
    let pull = |bit: u64| if on(bit) { u8::MAX } else { 0 };
    Controls {
        south,
        east,
        west,
        north,
        left_shoulder: on(npad::L),
        right_shoulder: on(npad::R),
        back: on(npad::MINUS),
        start: on(npad::PLUS),
        left_stick: on(npad::STICK_L),
        right_stick: on(npad::STICK_R),
        up: on(npad::UP),
        down: on(npad::DOWN),
        left: on(npad::LEFT),
        right: on(npad::RIGHT),
        left_x: axis(sticks[0]),
        left_y: axis(sticks[1]),
        right_x: axis(sticks[2]),
        right_y: axis(sticks[3]),
        left_trigger: pull(npad::ZL),
        right_trigger: pull(npad::ZR),
    }
}

/// Minus and the right stick's click as the console combination reads them.
#[derive(Default)]
struct Combo {
    /// When Minus went down, while it is held.
    minus_since: Option<Instant>,
    /// The combination was made with this press of Minus: neither button reaches the game.
    made: bool,
    /// The right stick's click is kept from the game until it is let go.
    stick_held_back: bool,
    /// A short press of Minus reaches the game until then.
    tap_until: Option<Instant>,
}

impl Combo {
    /// `buttons` as the game gets them at `now`; true when the combination was just made.
    fn step(&mut self, mut buttons: u64, now: Instant) -> (u64, bool) {
        let mut made_now = false;
        if buttons & npad::MINUS != 0 {
            let since = *self.minus_since.get_or_insert(now);
            if buttons & npad::STICK_R != 0 && !self.made && now - since < HOLD_BACK {
                self.made = true;
                self.stick_held_back = true;
                made_now = true;
            }
            if self.made || now - since < HOLD_BACK {
                buttons &= !npad::MINUS;
            }
        } else if let Some(since) = self.minus_since.take() {
            if !self.made && now - since < HOLD_BACK {
                self.tap_until = Some(now + TAP);
            }
            self.made = false;
        }
        if self.stick_held_back {
            self.stick_held_back = buttons & npad::STICK_R != 0;
            buttons &= !npad::STICK_R;
        }
        if self.tap_until.is_some_and(|until| now < until) {
            buttons |= npad::MINUS;
        } else {
            self.tap_until = None;
        }
        (buttons, made_now)
    }
}

/// The one pad: its last reading and packet number.
pub struct Pad {
    labels: bool,
    combo: Combo,
    last: Option<Controls>,
    packet: u32,
}

/// The Switch's pad, the face buttons as env.txt's `NVRS_SWITCH_BUTTONS` says, and its log line.
pub fn start() -> (Pad, String) {
    let labels = !std::env::var("NVRS_SWITCH_BUTTONS").is_ok_and(|v| v.trim() == "position");
    // Set up now and waited for: the game asks once, as its interface starts, whether a pad is
    // there, and its menus show the pad's buttons or the keys from that answer (nx_pad.c).
    // SAFETY: no arguments.
    let connected = unsafe { nx_pad_start_wait() };
    let line = format!(
        "nv-rs: game pads: the Switch's controls (handheld or player 1), {}, the face buttons by {} \
         (NVRS_SWITCH_BUTTONS), Minus with the right stick's click the console (the game's own \
         Controls settings turn the pad and its vibration off)",
        if connected { "connected" } else { "none connected at the start (the game is told one is)" },
        if labels { "their letters" } else { "position" }
    );
    let pad = Pad {
        labels,
        combo: Combo::default(),
        last: None,
        packet: 0,
    };
    (pad, line)
}

impl Pad {
    fn read(&mut self) -> Option<Controls> {
        let mut out = NxPad::default();
        // SAFETY: `out` is nx_pad.c's struct, written whole.
        unsafe { nx_pad_read(&mut out) };
        BUTTONS.store(out.buttons, Ordering::Relaxed);
        let (buttons, made) = self.combo.step(out.buttons, Instant::now());
        if made {
            // DIK_GRAVE, the console's key.
            crate::d3d9real::tap_key(0x29);
        }
        // Not connected: nx_pad_read left everything at 0, nothing held (the module documentation).
        let sticks = [out.left_x, out.left_y, out.right_x, out.right_y];
        Some(controls(buttons, sticks, self.labels))
    }
}

impl PadList for Pad {
    fn count(&mut self) -> usize {
        self.last = self.read();
        usize::from(self.last.is_some())
    }

    fn get_state(&mut self, n: usize, state: &mut [u8; 16]) -> u32 {
        let Some(now) = self.last.filter(|_| n == 0) else {
            return ERROR_DEVICE_NOT_CONNECTED;
        };
        let before = super::PadState::from_bytes(state);
        if now.state(before.packet) != before {
            self.packet = self.packet.wrapping_add(1);
            *state = now.state(self.packet).to_bytes();
        }
        ERROR_SUCCESS
    }

    fn set_state(&mut self, n: usize, left: u16, right: u16) -> u32 {
        // SAFETY: plain values.
        if n == 0 && unsafe { nx_pad_rumble(left, right) } {
            ERROR_SUCCESS
        } else {
            ERROR_DEVICE_NOT_CONNECTED
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_face_buttons_go_by_position_or_by_letter() {
        let by_position = controls(npad::B | npad::X, [0; 4], false);
        assert!(by_position.south && by_position.north && !by_position.east);
        let by_letter = controls(npad::B | npad::X, [0; 4], true);
        assert!(by_letter.east && by_letter.west && !by_letter.south);
    }

    #[test]
    fn the_triggers_are_all_or_nothing_and_the_sticks_pass_through() {
        let c = controls(npad::ZR, [32767, -32767, 5, -5], false);
        assert_eq!((c.left_trigger, c.right_trigger), (0, 255));
        assert_eq!(
            (c.left_x, c.left_y, c.right_x, c.right_y),
            (32767, -32767, 5, -5)
        );
    }

    #[test]
    fn minus_with_the_right_stick_is_the_console_and_neither_reaches_the_game() {
        let t = Instant::now();
        let ms = |n| t + Duration::from_millis(n);
        let mut c = Combo::default();
        assert_eq!(c.step(npad::MINUS, ms(0)), (0, false));
        assert_eq!(c.step(npad::MINUS | npad::STICK_R, ms(50)), (0, true));
        assert_eq!(c.step(npad::MINUS | npad::STICK_R, ms(600)), (0, false));
        assert_eq!(c.step(npad::STICK_R, ms(700)), (0, false));
        assert_eq!(c.step(0, ms(710)), (0, false));
        assert_eq!(c.step(npad::STICK_R, ms(720)), (npad::STICK_R, false));
    }

    #[test]
    fn a_short_minus_is_a_tap_and_a_long_one_is_held() {
        let t = Instant::now();
        let ms = |n| t + Duration::from_millis(n);
        let mut c = Combo::default();
        assert_eq!(c.step(npad::MINUS, ms(0)).0, 0);
        assert_eq!(c.step(0, ms(100)).0, npad::MINUS);
        assert_eq!(c.step(0, ms(150)).0, npad::MINUS);
        assert_eq!(c.step(0, ms(250)).0, 0);
        assert_eq!(c.step(npad::MINUS, ms(1000)).0, 0);
        assert_eq!(c.step(npad::MINUS, ms(1500)).0, npad::MINUS);
        assert_eq!(c.step(0, ms(1600)).0, 0);
    }
}
