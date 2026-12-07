# Vendored crates

Third-party crates kept in the repository so that we can change them. The workspace's
`[patch.crates-io]` (root `Cargo.toml`) puts each in place of its crates.io copy; `exclude =
["vendor"]` keeps them out of the workspace, so `cargo fmt --all`, clippy and the workspace tests
leave their code as published.

## wgpu-hal 30.0.1

- Source: the crates.io package `wgpu-hal` 30.0.1 (gfx-rs developers, https://github.com/gfx-rs/wgpu,
  commit 40f4a34ebaf56f9a046231f54125ad046239d3f3, folder `wgpu-hal`), copied from the local cargo
  registry. Left out: the `examples` folder and the packaging files (`Cargo.toml.orig`, `Cargo.lock`,
  `.cargo_vcs_info.json`); git keeps `src/vulkan/descriptor.rs` with LF line ends like every `.rs`.
- Licence: MIT OR Apache-2.0, unchanged (`wgpu-hal/LICENSE.MIT`, `wgpu-hal/LICENSE.APACHE`).
- Why: the Vulkan backend is to make pipelines the way DXVK does (pipeline libraries, fast linking,
  dynamic state, optimised pipelines made in the background), so that a pipeline the game needs for
  the first time no longer stops a frame. wgpu and wgpu-core stay the published 30.0.1.
- Our changes are kept in their own files where possible, with few calls into the published code,
  so that they can be offered upstream (gfx-rs/wgpu #7302) and re-applied on a newer wgpu-hal.
  Every published file we changed says so in its first line.

### Changes

| Change | Files |
| --- | --- |
| Direct3D 12: compiled shaders kept as owned bytes, not as the compiler's blobs, whose reference count is not thread-safe (a use-after-free when several threads make pipelines from one shader with FXC, gfx-rs/wgpu #10547). Backport of upstream #10805, merged 2026-11-11 after 30.0.1 was published. | `src/dx12/mod.rs`, `src/dx12/device.rs`, `src/dx12/shader_compilation.rs` |
| Vulkan: dynamic rendering (`vkCmdBeginRendering`, Vulkan 1.3) in place of render pass and framebuffer objects on Vulkan 1.3 devices; older devices keep render passes. Pipelines are made for their attachment formats (`VkPipelineRenderingCreateInfo`) instead of a compatible render pass, which pipeline libraries need. | new `src/vulkan/dynamic_rendering.rs` and `src/vulkan/extras.rs` (the features our changes enable; `NV_WGPU_DYNAMIC_RENDERING=off` keeps render passes); calls from `src/vulkan/mod.rs`, `adapter.rs`, `command.rs`, `device.rs`; in `command.rs`, `begin_render_pass`'s colour-view and pass-start code moved unchanged into two helpers both paths call |
| Vulkan: render pipelines linked from pipeline libraries (`VK_EXT_graphics_pipeline_library`) without link-time optimisation, the way DXVK makes them: a vertex input, a vertex shader, a pixel shader and an output library, each made once per key and kept; cull mode, front face, depth bias and the depth and stencil tests dynamic (set when a pipeline is bound), so pipelines that differ only in those share one linked pipeline. Shader libraries use layouts of only the sets their stage sees (independent sets); draws bind descriptor sets with the layout's independent-sets variant. A pipeline without a fragment shader links DXVK's empty one. Devices without the extension, and pipelines it cannot make (a fragment shader run per sample on a multisampled target, a layout with a group no draw stage sees, a library the driver refuses), are made whole as before. `NV_WGPU_LIBRARIES=off` makes every pipeline whole; `NV_WGPU_LIBRARIES_TEST_REFUSE` refuses one kind of library, for tests. Translated and altered from DXVK v3.1.1 (zlib licence, its notice in the file). | new `src/vulkan/pipeline_library.rs`; `extras.rs`; calls from `src/vulkan/mod.rs`, `adapter.rs`, `command.rs`, `device.rs` |
| The Switch (target_os = "horizon", [switch/README.md](../switch/README.md)): Vulkan linked into the program (Mesa's NVK), so ash's linked entry points (`ash::Entry::linked`, ash without its default `loaded` feature) and no libloading there; the instance asks for `VK_NN_vi_surface` instead of the X11 and Wayland surfaces, and an Orbital window handle (a bare window pointer: libnx's `NWindow`) makes a vi surface (`create_surface_from_nwindow`); NVK, which reports no Vulkan conformance there, is not hidden as a non-compliant adapter. Nothing changes on other systems. | `Cargo.toml` (ash and libloading's targets), `src/vulkan/instance.rs`, `src/vulkan/adapter.rs` |

### Updating to a newer wgpu-hal

Copy the new version's package from the cargo registry over `wgpu-hal` (without `examples`),
re-apply the changes above (the new files as they are, the calls by hand), drop any change upstream
has taken, and move the pins in `crates/d3d9-wgpu/Cargo.toml` to the same version.

Some of our code mirrors published code and must follow it: diff these published functions
between 30.0.1 and the new version, and carry every change into ours.

- `src/vulkan/dynamic_rendering.rs` (`begin_rendering`) mirrors `command.rs`'s `begin_render_pass` and
  `end_render_pass` and `device.rs`'s `make_render_pass` (each attachment's load and store operations
  and layouts). The parts both use are shared helpers in `command.rs` (`color_attachment_view`,
  `pass_prologue`) and `conv.rs` (`make_attachment_key`, `map_attachment_ops`).
- `RenderingFormats` in the same file mirrors the render pass key `create_render_pipeline` makes.
- `src/vulkan/pipeline_library.rs`: `DynamicState::new` and the libraries' state mirror the rasterisation,
  depth-stencil, vertex input, blend and multisample state `create_render_pipeline` bakes; its unit
  tests keep a copy of that function's rasterisation and depth-stencil code (`tests::whole`), to be
  compared with the new version's.

After re-vendoring, replay a recording on Vulkan both ways (`NV_WGPU_DYNAMIC_RENDERING=off` takes the
published render pass path) and compare the pictures with the old build's. No CI step builds or tests
`vendor/` on its own (it is out of the workspace): run clippy and the unit tests of our modules on the
crate alone (`cargo clippy` and `cargo test --lib vulkan::pipeline_library`, features `vulkan,dx12`,
with its dev-dependencies left out to build offline), and d3d9-wgpu's frame tests on a Vulkan device
with pipeline libraries.

## wgpu 30.0.1 and wgpu-core 30.0.1

- Source: the crates.io packages `wgpu` and `wgpu-core` 30.0.1, copied from the local cargo
  registry, without the packaging files (`.cargo_vcs_info.json`, `Cargo.toml.orig`).
- Licence: MIT OR Apache-2.0, unchanged.
- Why: both allow the Vulkan backend only on Windows, Linux, Android and FreeBSD (their build
  scripts' `vulkan` and `windows_linux_android` aliases); the Switch (target_os = "horizon") draws
  on Vulkan too ([switch/README.md](../switch/README.md)). The only changes: `horizon` added to
  those aliases (`build.rs` of each), to wgpu-core's target for `wgpu-core-deps-windows-linux-android`,
  and, as that crate enables wgpu-hal's Vulkan only on its own four systems, wgpu-core depends on
  wgpu-hal with `vulkan` directly on horizon (`wgpu-core/Cargo.toml`). Each change is marked
  `nv-rs`. Updating: copy the new versions over and add `horizon` there again.

## libc 0.2.191

- Source: the crates.io package `libc` 0.2.191, copied from the local cargo registry, without the
  packaging files.
- Licence: MIT OR Apache-2.0, unchanged.
- Why: the Switch's newlib (devkitA64) as measured with its gcc ([switch/README.md](../switch/README.md)).
  0.2.191 has no 64-bit ARM newlib types (`compile_error!("unsupported target")` for horizon on
  aarch64), and its `blkcnt_t` and `blksize_t` are 32-bit where the Switch's are 64-bit, which
  makes `struct stat` too short. `src/unix/newlib/mod.rs` gets the Switch's `dev_t`, `ino_t`,
  `off_t`, `blkcnt_t` and `blksize_t` (by `switch/patch_libc.py`, which patches std's own libc the
  same way), and `src/unix/newlib/horizon/mod.rs` newlib's `O_NOFOLLOW` and `O_DIRECTORY`, which
  zip uses. Every change is for `target_os = "horizon"` with `target_arch = "aarch64"` only, marked
  `nv-rs`. Updating: copy the new version over, run `switch/patch_libc.py` on it, add the two flags.
