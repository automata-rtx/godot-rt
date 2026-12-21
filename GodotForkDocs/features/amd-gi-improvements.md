# Optional AMD GI improvements

In 4.8 Project Settings, use General with Advanced Settings enabled and search for `amd_gi`.
Setting keys and runtime access are unchanged.

The second-bounce estimator defaults to **2** and emitter-transition history retention to **on**.
The three other switches default to **off**. These options keep the primary ray budget unchanged.

Use live `ProjectSettings` keys under
`rendering/global_illumination/amd_gi/improvements/`:

| Key | Practical effect | Tradeoff |
| --- | --- | --- |
| `multibounce_estimator` | 0 original, 1 average actual traces including misses, 2 also weight history by the number of new samples. All require `multibounce`. | The original can become much brighter as the tracing probability falls. The corrected modes can expose underlit surfaces. Check dark corners against a reference before authoring compensation. |
| `responsive_history` | Repeated lighting changes replace stale bounce sooner. Stable regions recover longer history. | Mistaking sampling noise for change can increase noise. Extra cache bandwidth and 22 MiB metadata, or 44 MiB with multibounce, at default capacity. No extra rays. |
| `demand_scheduling` | Spend the existing probe-update budget on missing, changing, or overdue regions. | More selection work; different rays can cost different amounts. Does not increase spatial resolution. Change priority uses `responsive_history`; coverage and age priority work independently. |
| `cache_transitions` | Blend fine lighting into its immediate coarser estimate near the sample threshold. | Detail appears earlier and more gradually, potentially admitting noise or blur. No extra persistent storage or rays. Does not fix transitions between world-cell size levels. |
| `retain_history_on_emitter_transitions` | Keep settled GI when a mesh briefly starts or stops emitting in a scene with a powered directional, omni, or spot light. Sky-only and sole-emitter scenes keep the original reset. | The indirect flash can appear weaker or linger. With light resampling enabled, a simultaneous change to the ordinary light list can discard one frame of light selections. |

Switching any option resets GI history for a clean comparison. Response toggles
also resize cache storage. Let these application costs settle before measuring.
For the original sampling comparison, set `improvements/multibounce_estimator` and
`near_field/sampling_mode` to 0 under `rendering/global_illumination/amd_gi/`
and turn off all four improvement switches. GI disabled allocates/renders
none of this optional metadata or work.

```gdscript
const GI_IMPROVEMENTS := "rendering/global_illumination/amd_gi/improvements/"
ProjectSettings.set_setting(GI_IMPROVEMENTS + "responsive_history", true)
```

For diagnosis use native resolution with FSR2/TAA **off**, quarter sampling, and
the GI denoiser **on**. Compare the same frame after a light change, not just
settled images. FSR2 Native AA is reserved for final presentation comparisons.
Disable VBAO while diagnosing. Do not infer GPU timings from cloud CPU rendering.

The optional response mode detects smaller changes in dark bounce and
shortens history more effectively when change is confirmed. Flashlight bounce
responds sooner, with some additional noise. Tested scheduler and cache-transition
alternatives did not justify changing their current values.

Prior software-Vulkan experiments are not current target-GPU acceptance. The
owner found the responsive-history trial unsatisfactory for flashlight bounce;
do not present it as an accepted fix. Flashlight-prioritized updates remain a
deferred proposal, with no priority-light tag or scheduling API implemented.
