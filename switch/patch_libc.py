"""Gives libc's newlib module the Switch's own types (devkitA64's newlib, measured with its gcc:
dev_t and ino_t 2 bytes, off_t, blksize_t and blkcnt_t 8; struct stat 104 bytes). Run on an
unpacked libc 0.2.189 or 0.2.191; marks the file so a second run changes nothing."""
import sys

path = sys.argv[1] + "/src/unix/newlib/mod.rs"
s = open(path, encoding="utf-8").read()
MARK = "nv-rs: the Switch (devkitA64's newlib)"
if MARK in s:
    sys.exit(0)

old = "pub type blkcnt_t = i32;\npub type blksize_t = i32;\n"
new = f"""cfg_if! {{
    // {MARK}: 64-bit blkcnt_t and blksize_t, as its sys/types.h.
    if #[cfg(all(target_os = "horizon", target_arch = "aarch64"))] {{
        pub type blkcnt_t = i64;
        pub type blksize_t = i64;
    }} else {{
        pub type blkcnt_t = i32;
        pub type blksize_t = i32;
    }}
}}
"""
assert s.count(old) == 1, "blkcnt_t"
s = s.replace(old, new)

for first in (
    'cfg_if! {\n    if #[cfg(any(target_os = "espidf", target_os = "vita"))] {\n        pub type dev_t',
    'cfg_if! {\n    if #[cfg(any(target_os = "espidf"))] {\n        pub type dev_t',
):
    if s.count(first) == 1:
        rest = first.split("\n    if ", 1)[1]
        s = s.replace(
            first,
            f"""cfg_if! {{
    // {MARK}: 16-bit dev_t and ino_t, 64-bit off_t.
    if #[cfg(all(target_os = "horizon", target_arch = "aarch64"))] {{
        pub type dev_t = c_short;
        pub type ino_t = c_ushort;
        pub type off_t = i64;
    }} else if {rest}""",
        )
        break
else:
    raise SystemExit("dev_t block not found")

open(path, "w", encoding="utf-8", newline="").write(s)
print("patched", path)
