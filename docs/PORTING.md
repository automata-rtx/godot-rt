# GodotRT 4.8 • Rebuild and integration map

Base revision `4.8-stable` (`6b1d9928da`). Use [the single-file game guide](../GodotForkDocs/FORK_GUIDE.md) for project code and [the feature index](../GodotForkDocs/README.md) for individual settings. These are the boundaries to preserve when rebuilding on another Godot release.

| Feature branch | Prerequisite | Implementation and verification |
| --- | --- | --- |
| `feature/4.8-screen-space-shadows` | Upstream directional contact shadows | [Contact shadows](internals/screen-space-shadows.md) • keep the native light list and the optional restricted-caster prepass |
| `feature/4.8-vbao` | Upstream SSAO | [VBAO](internals/ambient-occlusion.md) • one final AO writer per view |
| `feature/4.8-rt-core` | Vulkan and RenderingDevice | [Shared geometry](internals/shared-raytracing.md) • [device tests](validation/rt-core/README.md) |
| `feature/4.8-rt-shadows` | Shared RT core | [Shadow routing, filters and fallback](internals/rt-shadows.md) • [shader checks](validation/rt-shadows/check_shaders.py) |
| `feature/4.8-amd-gi` | Same RT core | [GI](internals/amd-gi.md) • [materials](internals/rt-materials.md) • [loading](internals/amd-gi-preparation.md) • [shader checks](validation/amd-gi/check_shaders.py) • [lighting lab](validation/amd-gi/BOUNCE_LAB.md) |
| `feature/4.8-streamline` | Windows Vulkan | [DLSS, temporal scaling and final presentation](internals/dlss.md) |
| `feature/4.8-hybrid-pip` | Streamline | [Regional scheduling, masking and FG](internals/hybrid-pip.md) • [validation](validation/hybrid_pip/README.md) |

## Checks on `integration/4.8`

1. Integrate the shared RT core once. Resolve its startup switch and device features in the base RD renderer constructor before Forward+ constructs either consumer. Retain the startup fix from `1ace1e1a8f`. A late check can leave a capable GPU on maps. Keep one geometry cache and update scope, separate top-level structures, independent shadow and GI eligibility and same-frame pose updates.
2. Preserve the native contact and streaming bindings, both RT light slots and material capture. Reconcile CPU records with shader layouts and `misc/scripts/check_forward_plus.py`. Verify the combined restricted-contact, normal/roughness, velocity and GI depth variants. Exercise shadows and GI independently and together, including failure and fallback. Check VBAO and contacts on the same view.
3. Port Streamline before the regional compositor. Keep a single owner of presentation, separate reconstruction handles and histories per region, and the normal camera buffers during ADS. The standalone regional branch can run without the lighting branches. The integrated route requires a supported, ready AMD GI batch. Share scene collection and light setup, then render each region with its own depth, motion and screen effects.
4. Build matching editor and export templates. Check the ordinary camera, repeated ADS, resize, teardown and unavailable features. Validate real and generated frames separately. Check moving eye relief, HUD masking on and off and a pan crossing the rim. Headless checks and a successful compile do not establish image quality.

Keep implementation notes beside the owning feature. Update this map and the portable guide whenever combined behavior changes. Avoid copying standalone-branch limitations into the combined guide.
