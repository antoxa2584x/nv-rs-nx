//! The Switch's screen test through wgpu (env.txt's `NVRS_SWITCH_SCREEN_TEST=1`), after
//! switch/nx_screen_test.c's Vulkan phases and before the game's device: wgpu's own instance,
//! surface and device on the screen, a clear and a present, 2 s for each of two colours.
//!
//! - magenta: each frame taken, cleared and presented on this thread;
//! - cyan: taken and cleared here, presented from another thread (as the device's queue thread
//!   presents the game's frames).
//!
//! The Vulkan phases showed on the console, every way the frame was filled (wgpu's own way among
//! them), while the game's frames stayed black: colours here put the fault in the game's device
//! (its threads, its instances, its frames), black here in wgpu itself.

use crate::window::GameWindow;
use std::sync::Arc;
use std::time::{Duration, Instant};

/// Runs both phases on `screen`; every step in the log. The surface and device are dropped at
/// the end, before the game's are made.
pub fn screen_test(screen: Arc<dyn GameWindow>) {
    eprintln!("NV_D3D9 wgpu: screen test: start, magenta (one thread) then cyan (present on another)");
    if let Err(e) = run(screen) {
        eprintln!("NV_D3D9 wgpu: screen test: stopped: {e}");
    }
    eprintln!("NV_D3D9 wgpu: screen test: done");
}

fn run(screen: Arc<dyn GameWindow>) -> Result<(), String> {
    let instance = wgpu::Instance::new(wgpu::InstanceDescriptor {
        backends: wgpu::Backends::VULKAN,
        ..wgpu::InstanceDescriptor::new_without_display_handle()
    });
    let surface = instance
        .create_surface(wgpu::SurfaceTarget::from(screen))
        .map_err(|e| format!("create_surface: {e}"))?;
    let adapter = crate::device::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::HighPerformance,
        force_fallback_adapter: false,
        compatible_surface: Some(&surface),
        apply_limit_buckets: false,
    }))
    .map_err(|e| format!("request_adapter: {e}"))?;
    let (device, queue) = crate::device::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default()))
        .map_err(|e| format!("request_device: {e}"))?;
    let caps = surface.get_capabilities(&adapter);
    let format = if caps.formats.contains(&wgpu::TextureFormat::Rgba8Unorm) {
        wgpu::TextureFormat::Rgba8Unorm
    } else {
        *caps.formats.first().ok_or("no format")?
    };
    let config = wgpu::SurfaceConfiguration {
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
        format,
        width: 1280,
        height: 720,
        present_mode: wgpu::PresentMode::Fifo,
        color_space: wgpu::SurfaceColorSpace::Auto,
        desired_maximum_frame_latency: 2,
        alpha_mode: wgpu::CompositeAlphaMode::Opaque,
        view_formats: vec![],
    };
    surface.configure(&device, &config);
    eprintln!("NV_D3D9 wgpu: screen test: {format:?}, {:?}", adapter.get_info().name);
    let (tx, rx) = std::sync::mpsc::channel::<wgpu::SurfaceTexture>();
    let presenting = queue.clone();
    let presenter = std::thread::Builder::new()
        .name("nv-screen-test".into())
        .spawn(move || {
            let mut n = 0u32;
            for frame in rx {
                presenting.present(frame);
                n += 1;
            }
            n
        })
        .map_err(|e| format!("the presenting thread: {e}"))?;
    let mut tx = Some(tx);
    for (name, colour, elsewhere) in [
        ("magenta", wgpu::Color { r: 1.0, g: 0.0, b: 1.0, a: 1.0 }, false),
        ("cyan", wgpu::Color { r: 0.0, g: 1.0, b: 1.0, a: 1.0 }, true),
    ] {
        let start = Instant::now();
        let (mut frames, mut missed) = (0u32, 0u32);
        while start.elapsed() < Duration::from_secs(2) {
            let frame = match surface.get_current_texture() {
                wgpu::CurrentSurfaceTexture::Success(t) | wgpu::CurrentSurfaceTexture::Suboptimal(t) => t,
                other => {
                    missed += 1;
                    if missed == 1 {
                        eprintln!("NV_D3D9 wgpu: screen test: {name}: no frame: {other:?}");
                    }
                    std::thread::sleep(Duration::from_millis(16));
                    continue;
                }
            };
            let view = frame.texture.create_view(&Default::default());
            let mut encoder = device.create_command_encoder(&Default::default());
            encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("screen test"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(colour),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                ..Default::default()
            });
            queue.submit([encoder.finish()]);
            if elsewhere {
                if let Some(tx) = &tx {
                    let _ = tx.send(frame);
                }
            } else {
                queue.present(frame);
            }
            frames += 1;
        }
        eprintln!("NV_D3D9 wgpu: screen test: {name}: {frames} frames, {missed} not had");
    }
    // The channel closed: the presenting thread ends once it has presented what it was sent.
    drop(tx.take());
    let presented = presenter.join().unwrap_or(0);
    eprintln!("NV_D3D9 wgpu: screen test: {presented} presented on the other thread");
    let _ = device.poll(wgpu::PollType::wait_indefinitely());
    Ok(())
}
