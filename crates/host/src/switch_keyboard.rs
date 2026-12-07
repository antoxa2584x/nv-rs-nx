//! The Switch's software keyboard for the game's text entry (target_os = "horizon",
//! switch/README.md): the console has no keyboard, so where the game asks for typed text the
//! system's keyboard comes up over it (switch/nx_pad.c's `nx_keyboard`), and its text goes to the
//! game as typed keys, through the game's own path for them.
//!
//! - The text box (`TextEditMenu`, `007e6320`: the character's name at Doc Mitchell's, and the
//!   mods' text input that opens it): a moment after it opens ([`ASK_AFTER`] of the interface's
//!   menu frames) the keyboard asks with the box's prompt and its text; the box's text is then
//!   replaced and Enter pressed, which takes the text when the box accepts it. A text the box
//!   refuses (an empty name) keeps it open, and the keyboard asks again; a keyboard closed with B
//!   leaves the box to the pad until Y brings the keyboard back (A is the box's own confirm).
//! - The console (`~`, Minus with the right stick's click on the Switch: `xinput/horizon.rs`): the
//!   keyboard asks for a command when it opens; Enter runs it, and the console stays open to read
//!   what it printed. Y asks for the next command; a keyboard closed with B closes the console.
//!
//! The keys go in through the interface manager's key repeat (`00716730`, registered over), which
//! its menu frame asks every frame no key came: one queued key a frame, as the console and the
//! frontmost menu get typed characters (the console first: `idle_gamepad_events`). They are the
//! game's code page's characters (`engine_platform::code_page::game_page`); a character it has
//! none for is left out.

use engine::prelude::*;
use engine::units::fallout_interface::interfacemanager::fn_00716730;
use std::collections::VecDeque;
use std::sync::Mutex;

/// The interface manager's key repeat (`00716730`).
pub const KEY_REPEAT: u32 = 0x0071_6730;
/// The open `TextEditMenu` (0 when none) and its tiles: the prompt (+0x30); its editor (+0x34).
const TEXT_EDIT_MENU: u32 = 0x011d_aec4;
const PROMPT_TILE: u32 = 0x30;
const EDITOR: u32 = 0x34;
/// The editor's text (`00458b50`) and a tile's string trait (`00a011f0`, trait `0xfc4`).
const EDITOR_TEXT: u32 = 0x0045_8b50;
const GET_STRING_TRAIT: u32 = 0x00a0_11f0;
const TRAIT_STRING: u32 = 0xfc4;
/// The console (`MenuConsole::Instance`'s singleton, 0 before its first use) and its `cVisible`.
const CONSOLE_INSTANCE: u32 = 0x011d_8ce8;
const CONSOLE_VISIBLE: u32 = 0x38;
/// The menu keys: delete before the cursor, delete at it, Enter.
const BACKSPACE: u32 = 0x8000_0000;
const DELETE: u32 = 0x8000_0007;
const ENTER: u32 = 0x8000_0008;
/// DirectInput's `~` (`DIK_GRAVE`), the console's key.
const DIK_GRAVE: u8 = 0x29;
/// How many of the interface's menu frames the text box or the console shows before the keyboard
/// comes up over it (a third of a second at 60 fps).
pub const ASK_AFTER: u32 = 20;
/// The longest text asked: a name, a console command.
const NAME_LENGTH: u32 = 64;
const COMMAND_LENGTH: u32 = 255;

#[cfg(target_os = "horizon")]
extern "C" {
    /// switch/nx_pad.c: the system's keyboard; 1 with the text, 0 when it was cancelled.
    fn nx_keyboard(
        header: *const std::ffi::c_char,
        initial: *const std::ffi::c_char,
        max_len: u32,
        out: *mut std::ffi::c_char,
        out_len: usize,
    ) -> i32;
}

/// The system's keyboard with `header` and the starting text `initial` (UTF-8): the text typed,
/// `None` when it was cancelled.
#[cfg(target_os = "horizon")]
fn ask(header: &str, initial: &str, max_len: u32) -> Option<String> {
    let c = |s: &str| std::ffi::CString::new(s.replace('\0', "")).unwrap_or_default();
    let (header, initial) = (c(header), c(initial));
    let mut out = vec![0u8; max_len as usize * 4 + 1];
    // SAFETY: two C strings and `out`'s length.
    let ok = unsafe {
        nx_keyboard(
            header.as_ptr(),
            initial.as_ptr(),
            max_len,
            out.as_mut_ptr().cast(),
            out.len(),
        )
    };
    let end = out.iter().position(|&b| b == 0).unwrap_or(out.len());
    (ok == 1).then(|| String::from_utf8_lossy(&out[..end]).into_owned())
}

#[cfg(not(target_os = "horizon"))]
fn ask(_: &str, _: &str, _: u32) -> Option<String> {
    None
}

/// What the keyboard keeps between the interface's frames.
#[derive(Default)]
struct Keyboard {
    /// The keys still to go to the game, one a frame.
    queue: VecDeque<u32>,
    /// The text box last seen open (0: none), and whether it wants text from the keyboard (when
    /// it opens, again after a text it refused, and at Y).
    text_box: u32,
    box_asks: bool,
    /// The menu frames the text box or the console has shown since it opened or was last asked for.
    waited: u32,
    /// The console is open.
    console_open: bool,
    /// The console wants a command from the keyboard (when it opens, and at Y).
    console_asks: bool,
    /// Y was held at the last frame.
    y_held: bool,
}

static KEYBOARD: Mutex<Keyboard> = Mutex::new(Keyboard {
    queue: VecDeque::new(),
    text_box: 0,
    box_asks: false,
    waited: 0,
    console_open: false,
    console_asks: false,
    y_held: false,
});

/// Registers the key repeat that types the keyboard's text ([`key_repeat`]).
pub fn install(e: &mut Engine) {
    let (at, f) = engine::entry!(0x0071_6730, key_repeat(Ptr, f32) -> u32);
    e.register(at, f);
}

/// Text in UTF-8 as the game's characters (its code page's bytes): the characters it has.
fn game_bytes(text: &str) -> Vec<u8> {
    let page = engine_platform::code_page::game_page();
    text.chars()
        .filter_map(|c| page.byte(u32::from(c)))
        .filter(|&b| b >= 0x20)
        .collect()
}

/// The game's characters as UTF-8.
fn utf8(bytes: &[u8]) -> String {
    String::from_utf16_lossy(&engine_platform::code_page::game_page().to_wide(bytes))
}

/// The keys that replace a text box's text of `old` characters with `text` and press Enter: the
/// old text deleted on both sides of the cursor, wherever it is.
pub fn replacing(old: usize, text: &[u8]) -> Vec<u32> {
    let mut keys = vec![DELETE; old];
    keys.extend(std::iter::repeat(BACKSPACE).take(old));
    keys.extend(text.iter().map(|&b| u32::from(b)));
    keys.push(ENTER);
    keys
}

/// The key repeat (`00716730`): the game's own first; when it has none, the next key the keyboard
/// queued, or the keyboard itself when the text box or the console waits for text.
fn key_repeat(e: &mut Engine, this: Ptr, rate: f32) -> u32 {
    let key = fn_00716730(e, Ptr::new(this.addr()), rate);
    if key != 0 {
        return key;
    }
    let mut k = KEYBOARD
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if let Some(next) = k.queue.pop_front() {
        return next;
    }
    let y = engine_platform::xinput::horizon::buttons() & engine_platform::xinput::horizon::npad::Y
        != 0;
    let y_pressed = y && !k.y_held;
    k.y_held = y;
    let menu = e.global::<u32>(TEXT_EDIT_MENU);
    if menu != k.text_box {
        k.text_box = menu;
        k.box_asks = true;
        k.waited = 0;
    }
    if menu != 0 {
        if y_pressed {
            k.box_asks = true;
            k.waited = ASK_AFTER;
        }
        if !k.box_asks {
            return 0;
        }
        k.waited += 1;
        if k.waited < ASK_AFTER {
            return 0;
        }
        k.waited = 0;
        let prompt = e.mem.u32(menu + PROMPT_TILE);
        let prompt = if prompt != 0 {
            let at = e.call(GET_STRING_TRAIT, &args![prompt, TRAIT_STRING]).u32();
            if at != 0 {
                e.mem.cstr(at)
            } else {
                Vec::new()
            }
        } else {
            Vec::new()
        };
        let at = e.call(EDITOR_TEXT, &args![menu + EDITOR]).u32();
        let old = if at != 0 { e.mem.cstr(at) } else { Vec::new() };
        drop(k);
        let typed = ask(&utf8(&prompt), &utf8(&old), NAME_LENGTH);
        let mut k = KEYBOARD
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        // Typed: asked again should the box refuse the text and stay open. Cancelled: the box is
        // the player's until Y.
        k.box_asks = typed.is_some();
        if let Some(text) = typed {
            k.queue = replacing(old.len(), &game_bytes(&text)).into();
        }
        return k.queue.pop_front().unwrap_or(0);
    }
    let console = e.global::<u32>(CONSOLE_INSTANCE);
    let visible = console != 0 && e.mem.i8(console + CONSOLE_VISIBLE) > 0;
    if !visible {
        k.console_open = false;
        k.waited = 0;
        return 0;
    }
    if !k.console_open {
        k.console_open = true;
        k.console_asks = true;
        k.waited = 0;
    }
    if y_pressed {
        k.console_asks = true;
        k.waited = ASK_AFTER;
    }
    if !k.console_asks {
        return 0;
    }
    k.waited += 1;
    if k.waited < ASK_AFTER {
        return 0;
    }
    k.waited = 0;
    k.console_asks = false;
    drop(k);
    let typed = ask("Console", "", COMMAND_LENGTH);
    let mut k = KEYBOARD
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    match typed {
        Some(text) => {
            k.queue = game_bytes(&text).into_iter().map(u32::from).collect();
            k.queue.push_back(ENTER);
        }
        None => engine_platform::d3d9real::tap_key(DIK_GRAVE),
    }
    k.queue.pop_front().unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_old_text_goes_on_both_sides_of_the_cursor_then_the_new_text_and_enter() {
        assert_eq!(
            replacing(2, b"Ab"),
            vec![DELETE, DELETE, BACKSPACE, BACKSPACE, 0x41, 0x62, ENTER]
        );
        assert_eq!(replacing(0, b""), vec![ENTER]);
    }
}
