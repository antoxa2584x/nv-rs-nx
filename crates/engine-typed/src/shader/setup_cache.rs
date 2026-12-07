//! `NV_SETUP_CACHE` (port-added, not exe behaviour; off by default): the shadow light shader's per-geometry
//! matrices kept and used again while their inputs stay the same. A geometry drawn in several passes of a frame
//! has its model matrix inverted ([`super::geometry`]'s `inverse_4x4`, `00c4c2d0`) and its world and world-view
//! matrices made ([`super::accumulator::set_world_view_constants`], `00b7c750`) again in each one, from the same
//! transform under the same camera; on the Switch the two took 5 us a draw (2026-12-07, `NV_SETUP_TIME`).
//!
//! Each entry holds the very words the work read and the words it wrote. A use compares every input word with
//! the entry's (the key is what was read, not where nor when: a geometry that moved, a camera that turned, a
//! light direction that changed or a packet image at the same stack address is a miss), and on a match writes
//! the same words the work would have written, makes the same device upload and the same render state call. The
//! work itself is pure maths on those inputs (`f64` rounded where the exe stores a float, the same on one
//! thread), so a match gives the same bits. Each thread has its own entries (the world matrix is also made on
//! another game thread, at its own precision).
//!
//! `NV_SETUP_CACHE=1` uses the entries; `check` makes the work every time and compares it with the entry where
//! one matched (the counters' `differed` must stay 0); unset or `0`, nothing here runs. With the kept draw
//! records building (`NV_DRAW_ITEMS`) the work is always made: a record notes its calls.

use std::cell::{Cell, RefCell};
use std::sync::OnceLock;

/// `NV_SETUP_CACHE`.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Mode {
    Off,
    On,
    Check,
}

pub fn mode() -> Mode {
    static MODE: OnceLock<Mode> = OnceLock::new();
    *MODE.get_or_init(|| match std::env::var("NV_SETUP_CACHE").as_deref().map(str::trim) {
        Ok("1") => Mode::On,
        Ok("check") => Mode::Check,
        _ => Mode::Off,
    })
}

/// Entries a thread keeps of each kind: the geometries of a busy frame's passes, indexed by their transform's
/// address (one entry a slot; a newer geometry at the same slot replaces the older).
const SLOTS: usize = 1024;

/// The inverse model matrix's inputs: the transform's 13 words (rotation, translation, scale).
pub type InverseKey = [u32; 13];
/// The world-view set-up's inputs: the transform's 13 words, the world origin (3), the renderer's view matrix
/// (16) and its two directions (3 and 3), and the renderer's address.
pub type WorldViewKey = [u32; 39];

/// What the world-view set-up wrote: the renderer's world matrix (16), its two model-space directions (3 and 3),
/// and the transposed world-view matrix uploaded to vertex constants 0 to 3 (16).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct WorldView {
    pub world: [u32; 16],
    pub directions: [u32; 6],
    pub upload: [u32; 16],
}

struct Slots<K, V> {
    keys: Vec<Option<K>>,
    values: Vec<V>,
}

impl<K: Copy + PartialEq, V: Copy + Default> Slots<K, V> {
    fn new() -> Self {
        Slots {
            keys: vec![None; SLOTS],
            values: vec![V::default(); SLOTS],
        }
    }

    fn get(&self, at: u32, key: &K) -> Option<V> {
        let i = slot(at);
        (self.keys[i].as_ref() == Some(key)).then(|| self.values[i])
    }

    fn put(&mut self, at: u32, key: K, value: V) {
        let i = slot(at);
        self.keys[i] = Some(key);
        self.values[i] = value;
    }
}

impl Default for WorldView {
    fn default() -> Self {
        WorldView {
            world: [0; 16],
            directions: [0; 6],
            upload: [0; 16],
        }
    }
}

/// A transform address's slot (transforms sit inside objects at least 0x40 apart).
fn slot(at: u32) -> usize {
    ((at >> 4) ^ (at >> 14)) as usize % SLOTS
}

thread_local! {
    static INVERSES: RefCell<Option<Slots<InverseKey, [u32; 16]>>> = const { RefCell::new(None) };
    static WORLD_VIEWS: RefCell<Option<Slots<WorldViewKey, WorldView>>> = const { RefCell::new(None) };
    /// Since the last [`take_counts`]: uses, misses, and (check) entries that differed from the work.
    static COUNTS: Cell<[u64; 6]> = const { Cell::new([0; 6]) };
}

fn count(index: usize) {
    COUNTS.with(|c| {
        let mut all = c.get();
        all[index] += 1;
        c.set(all);
    });
}

/// The inverse matrix kept for `key` at `at`, counted as a use or a miss.
pub fn inverse(at: u32, key: &InverseKey) -> Option<[u32; 16]> {
    let found = INVERSES.with(|s| s.borrow().as_ref().and_then(|s| s.get(at, key)));
    count(if found.is_some() { 0 } else { 1 });
    found
}

pub fn keep_inverse(at: u32, key: InverseKey, value: [u32; 16]) {
    INVERSES.with(|s| s.borrow_mut().get_or_insert_with(Slots::new).put(at, key, value));
}

/// The world-view set-up kept for `key` at `at`, counted as a use or a miss.
pub fn world_view(at: u32, key: &WorldViewKey) -> Option<WorldView> {
    let found = WORLD_VIEWS.with(|s| s.borrow().as_ref().and_then(|s| s.get(at, key)));
    count(if found.is_some() { 3 } else { 4 });
    found
}

pub fn keep_world_view(at: u32, key: WorldViewKey, value: WorldView) {
    WORLD_VIEWS.with(|s| s.borrow_mut().get_or_insert_with(Slots::new).put(at, key, value));
}

/// Check mode: an entry that matched its inputs but not the work's words (index 2 the inverse's, 5 the
/// world-view's).
pub fn differed(world_view: bool) {
    count(if world_view { 5 } else { 2 });
}

/// The counts since the last call (this thread's): inverse used, missed, differed; world-view used, missed,
/// differed.
pub fn take_counts() -> [u64; 6] {
    COUNTS.with(|c| c.replace([0; 6]))
}
