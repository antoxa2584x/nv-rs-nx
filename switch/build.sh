#!/bin/bash
# Builds nv-rs for the Nintendo Switch as a homebrew NRO (switch/README.md): target/switch/nv-rs.nro.
#
#   NVRS_SWITCH_NVK_LIB=<folder holding Mesa's static NVK libvulkan.a> switch/build.sh [PROFILE]
#
# PROFILE is a Cargo profile (default play; play-fast, play-opt or release for speed). Needs:
# devkitPro (DEVKITPRO, default /opt/devkitpro) with devkitA64 and libnx, the portlibs NVK links
# (switch-zlib, switch-libzstd, switch-libexpat), and the `nx` Rust toolchain that
# switch/make-toolchain.sh makes.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname -- "$here")
profile=${1:-play}
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
: "${NVRS_SWITCH_NVK_LIB:?set NVRS_SWITCH_NVK_LIB to the folder holding the static NVK libvulkan.a}"
export NVRS_SWITCH_NVK_LIB
# -Zbuild-std and a target file on the pinned stable compiler. std with unwinding (panic_unwind,
# libgcc's unwinder): the engine ends a game thread's ExitThread by unwinding it and catches
# unwinds throughout (real_threads.rs); with panic=abort the first thread to end aborted the program.
export RUSTC_BOOTSTRAP=1
# Native libraries come from the target's and the viewer's link arguments, in a devkitPro link's
# order (libc's own -lc would come before libnx: two fcntl). getrandom 0.4's source is the
# program's own (viewer/src/switch.rs).
export RUSTFLAGS="-Zlink-native-libraries=no --cfg getrandom_backend=\"custom\""
export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$root/target}
target=$here/aarch64-nintendo-switch-newlib.json
cd -- "$root"
cargo +nx build --locked -p nv-viewer --profile "$profile" \
    -Zbuild-std=std,panic_unwind -Zjson-target-spec --target "$target"
# Cargo's folder for a profile: "debug" for dev, the profile's own name otherwise.
dir=$profile
[ "$profile" = dev ] && dir=debug
elf=$CARGO_TARGET_DIR/aarch64-nintendo-switch-newlib/$dir/nv-viewer.elf
out=$CARGO_TARGET_DIR/switch
mkdir -p -- "$out"
version=$(git -C "$root" describe --always --dirty 2>/dev/null || echo unknown)
# The homebrew menu's entry: the game's name, nv-rs as its author, and the build.
"$DEVKITPRO/tools/bin/nacptool" --create "Fallout: New Vegas" "nv-rs" "$version" "$out/nv-rs.nacp"
icon=()
[ -f "$here/icon.jpg" ] && icon=(--icon="$here/icon.jpg")
"$DEVKITPRO/tools/bin/elf2nro" "$elf" "$out/nv-rs.nro" --nacp="$out/nv-rs.nacp" "${icon[@]}"
# The program with its symbols, beside the NRO: the log's crash and panic backtraces are offsets
# into it (addr2line -f -C -e nv-rs.elf 0xOFFSET).
cp -- "$elf" "$out/nv-rs.elf"
ls -l -- "$out/nv-rs.nro"
echo "Copy it to sdmc:/switch/nv-rs/nv-rs.nro, the game to sdmc:/switch/FalloutNV/, and start it"
echo "with title takeover (hold R while starting a game, then pick nv-rs in the homebrew menu)."
