# DLSS and Streamline on Godot 4.8

Super Resolution reconstructs the 3D image before the 2D interface is drawn. DLAA uses native resolution. Frame generation (FG) can insert one extra displayed frame between real frames. Gameplay and input still update at the original rate.

## Setup

Use **Windows x64, Forward+, Vulkan**, a supported NVIDIA RTX GPU and a current driver. FG needs RTX 40 series or newer with Reflex support. Put a matching signed NVIDIA runtime set beside each executable or set `rendering/streamline/binary_path` to its directory. The source tree includes headers only.

| Function | Files |
| --- | --- |
| Loader | `sl.interposer.dll`, `sl.common.dll` |
| Super Resolution and DLAA | `sl.dlss.dll`, `nvngx_dlss.dll` |
| Reflex and markers | `sl.reflex.dll`, `sl.pcl.dll` |
| Frame generation | `sl.dlss_g.dll`, `nvngx_dlssg.dll` |

Enable `rendering/streamline/enabled` and restart. It defaults off. Set `project_id` under the same prefix to a stable project GUID for distribution. Changes to the binary path, GUID or verbose logging take effect at startup.

Select **DLSS** as the viewport's 3D scaling mode (`Viewport.SCALING_3D_MODE_DLSS`). Typical scales are 1.0 for DLAA, 0.667 for Quality, 0.58 for Balanced, 0.5 for Performance and 0.333 for Ultra Performance. The runtime can constrain the actual input size. Leave `rendering/anti_aliasing/quality/dlss_preset` on Default. Forward+ falls back to FSR 2 if DLSS is unavailable at configuration time.

For DLSS or FSR 2 on a SubViewport, choose a continuous update mode such as **When Visible** or **Always**. Disabling updates pauses the view without changing its scaling mode. **Once** uses bilinear scaling for a single capture. Returning to continuous updates restores the requested upscaler when available. Check `RenderingServer.viewport_get_effective_scaling_3d_mode(viewport_rid)` after drawing.

Use `RenderingServer.viewport_get_upscaler_status(viewport_rid)` for the DLSS mode and preset text when available. It can be empty before a successful resolve or when another upscaler is active. Never parse this display string to drive gameplay. The effective mode describes the configured viewport. Regional builds report their child input and target sizes through HybridPiP status instead. Avoid separate viewport TAA with DLSS or FSR 2.

## Live settings under rendering/streamline

- `frame_generation` defaults off. Use a standalone game with one opaque SDR 3D view directly presented to the main window. A 1:1 rectangle is supported. The editor can upscale its 3D view but cannot generate frames. Offscreen SubViewports, XR, split views, HDR output and scaled window blits do not qualify.
- `hud_mask` defaults on. Standard CanvasLayer and Control UI need no manual masks. The renderer passes a clean scene before UI and requests separate HUD interpolation where it can extract coverage. If custom UI blending or screen-alpha reads look wrong, disable this setting to keep just the clean scene. World-space UI remains part of the scene.
- `reactive_mask` defaults off. This experimental transparency hint applies to 3D upscaling independently of the HUD.

With [HybridPiP](hybrid-pip.md), FG uses one final image and combined depth and motion. Leave HUD masking on for geometry-masked lens-only views. A compatible direct SDR pass can then extend hidden color and guides beneath the housing. Disabling HUD masking also disables this protection. Eye relief stays on the visible image. Check both sides of the rim in motion.

A paused SceneTree suspends FG. For loading screens that keep simulating beneath a menu, temporarily set `rendering/streamline/frame_generation` to false and restore the previous value afterward. Use a display-side frame counter to check interpolation. The game's simulation FPS alone cannot verify it.
