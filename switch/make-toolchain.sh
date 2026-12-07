#!/bin/bash
# Makes the `nx` Rust toolchain the Switch build uses (switch/build.sh, switch/README.md): a copy of
# the pinned compiler (rust-toolchain.toml) whose standard library source has the three changes the
# Switch needs, linked into rustup as `nx`. The pinned toolchain itself is left as it is. Run again
# after a change here: each change is made once, and a toolchain made before it gets it. Cargo does
# not see a change to std's source (-Zbuild-std takes it from the toolchain), so a target folder
# built before keeps the old std until its fingerprint goes:
#   rm -rf target/aarch64-nintendo-switch-newlib/*/.fingerprint/std-*
#
#   switch/make-toolchain.sh
#
# The changes, all for target_os = "horizon" only:
# - std's set_perm_nofollow uses chmod there (1.99.1 calls fchmodat(AT_FDCWD, ...), which newlib on
#   the Switch has neither of; the Switch has no symbolic links);
# - std's rename replaces an existing file there: the SD card's file system refuses a rename onto
#   one (EEXIST, "os error 17"), so every write through a temporary renamed over the old file (the
#   saves, the pipeline cache and list) failed on a console. The file is removed and the rename
#   made again: not atomic, which that file system cannot be;
# - std's libc (0.2.189) gets the Switch's newlib types (switch/patch_libc.py: struct stat as
#   devkitA64's headers lay it out), through a [patch.crates-io] in the library workspace.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
channel=$(sed -n 's/^channel = "\(.*\)"/\1/p' "$here/../rust-toolchain.toml")
rustup toolchain install "$channel" --profile minimal --component rust-src
src=$(rustup run "$channel" rustc --print sysroot)
dst=${NX_TOOLCHAIN_DIR:-$HOME/.local/share/nvrs-nx-toolchain-$channel}
[ -d "$dst" ] || cp -a -- "$src" "$dst"
lib=$dst/lib/rustlib/src/rust/library

# std's set_perm_nofollow.
unix=$lib/std/src/sys/fs/unix.rs
if ! grep -q 'nv-rs: Horizon has no symbolic links' "$unix"; then
    python3 - "$unix" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = '        all(target_os = "linux", not(any(target_os = "espidf", target_os = "horizon"))) => {'
new = '''        // nv-rs: Horizon has no symbolic links and no fchmodat: a plain chmod.
        any(target_os = "espidf", target_os = "horizon") => {
            cvt_r(|| unsafe { libc::chmod(p.as_ptr(), perm.mode) }).map(|_| ())
        },
''' + old
assert s.count(old) == 1, "set_perm_nofollow changed: look at it again"
open(p, "w").write(s.replace(old, new))
PY
fi

# std's rename.
if ! grep -q 'nv-rs: the SD card refuses a rename onto a file' "$unix"; then
    python3 - "$unix" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = '''pub fn rename(old: &CStr, new: &CStr) -> io::Result<()> {
    cvt(unsafe { libc::rename(old.as_ptr(), new.as_ptr()) }).map(|_| ())
}'''
new = '''pub fn rename(old: &CStr, new: &CStr) -> io::Result<()> {
    let r = cvt(unsafe { libc::rename(old.as_ptr(), new.as_ptr()) }).map(|_| ());
    // nv-rs: the SD card refuses a rename onto a file (EEXIST): the file removed, then again. A
    // directory there is not removed (unlink refuses it) and the first error stands.
    #[cfg(target_os = "horizon")]
    if let Err(e) = &r {
        if e.raw_os_error() == Some(libc::EEXIST) && unsafe { libc::unlink(new.as_ptr()) } == 0 {
            return cvt(unsafe { libc::rename(old.as_ptr(), new.as_ptr()) }).map(|_| ());
        }
    }
    r
}'''
assert s.count(old) == 1, "rename changed: look at it again"
open(p, "w").write(s.replace(old, new))
PY
fi

# std's libc, with the Switch's types.
version=$(sed -n '/^name = "libc"$/{n;s/^version = "\(.*\)"/\1/p}' "$lib/Cargo.lock")
if [ ! -d "$lib/nx-libc" ]; then
    (cd -- "$lib" && cargo +"$channel" fetch >/dev/null)
    crate=$(ls -d "${CARGO_HOME:-$HOME/.cargo}"/registry/src/*/"libc-$version" | head -n 1)
    cp -r -- "$crate" "$lib/nx-libc"
fi
python3 "$here/patch_libc.py" "$lib/nx-libc"
grep -q 'nx-libc' "$lib/Cargo.toml" ||
    sed -i 's|^\[patch.crates-io\]$|[patch.crates-io]\n# nv-rs Switch: newlib types of devkitA64 (nx-libc/src/unix/newlib/mod.rs).\nlibc = { path = "nx-libc" }|' "$lib/Cargo.toml"

rustup toolchain link nx "$dst"
echo "The nx toolchain: $dst (rustc $(rustup run nx rustc --version))"
