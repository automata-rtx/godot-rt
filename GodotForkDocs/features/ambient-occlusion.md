# Visibility bitmask ambient occlusion (VBAO) • 4.8

VBAO darkens nearby surface contacts using visible depth and normals. It replaces the usual SSAO calculation for the selected view. It produces no bounced light. Thin rails and gaps are useful places to compare the two methods.

## Enable in Forward+

Enable **SSAO** on the active Environment. Set **SSAO → Method** to **Ground Truth**. Keep **Visibility Bitmask** enabled for VBAO.

```gdscript
environment.ssao_enabled = true
environment.ssao_method = Environment.SSAO_METHOD_GROUND_TRUTH
```

The Environment enum and project setting use different numbers. Prefer the named constants in scripts.

| Environment method | Behavior |
| --- | --- |
| `SSAO_METHOD_DEFAULT` (0) | Follows `rendering/environment/ssao/method`. Project value 0 is standard SSAO, 1 is Ground Truth. |
| `SSAO_METHOD_SCREEN_SPACE` (1) | Forces standard SSAO. |
| `SSAO_METHOD_GROUND_TRUTH` (2) | Requests Ground Truth. Orthographic and multiview use standard SSAO. |

New projects default to standard SSAO. When a level shares its Environment across views, duplicate the resource before making a camera-specific override. Switching the global method only affects environments set to Default. Existing fork settings keep their keys. For a live comparison, switch the method on the same Environment under the same lighting. Allow first-use shader setup before timing.

## Combining with AMD GI

Forward+ skips the bitmask pass in views using AMD GI unless the game opts in. The toggle permits the pass without enabling SSAO on the Environment. Standard SSAO and continuous horizon shading keep their normal behavior.

```gdscript
const FORCE_VBAO := "rendering/environment/ssao/ground_truth/force_with_amd_gi"
if ProjectSettings.has_setting(FORCE_VBAO):
    ProjectSettings.set_setting(FORCE_VBAO, force_vbao)
```

Store the preference in the game and apply it at startup. Keep it separate from the regular AO preference so old saves do not silently activate both effects. For a cheaper combined mode use Half Size with Quarter Resolution (0). VBAO filters its own inputs before shading. It affects native ambient and specular terms before the AMD GI buffers are composited. Full GI coverage can replace those terms, leaving little visible difference despite the extra GPU work. Compare moving silhouettes and weapon creases at each supported scale.

## Tune only if needed

Project settings below are under `rendering/environment/ssao/`. Use Advanced Settings to find the detailed controls.

- Start with **Half Size** on and `ground_truth/shading_rate` at Checkerboard (1). Quarter Resolution (0) spends roughly half as many gather samples. Disable Half Size for full internal resolution. At runtime use `RenderingServer.environment_set_ssao_quality()` for Half Size and fade distances.
- Adjust Environment intensity and power for strength. With `ground_truth/scale_radius_with_distance` on, radius 1 reaches 10% of screen height by default. Disable it for world units. Reduce radius first if silhouettes develop halos.
- Standard SSAO detail, horizon, sharpness, quality, adaptive target and blur passes do not tune VBAO. For sampling cost, adjust slices and steps. Turning off Visibility Bitmask compares against a continuous horizon.
- Inspect the SSAO debug view. Off-screen or hidden surfaces cannot contribute. Reduced sampling can leave visible patterns in motion. Check combined darkness if using contact shadows or other indirect lighting.
