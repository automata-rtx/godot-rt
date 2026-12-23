# Optional AMD GI improvements

In 4.8 Project Settings, use General with Advanced Settings enabled and search for `amd_gi`.
Setting keys and runtime access are unchanged.

The second-bounce estimator defaults to **2** and emitter-transition history retention to **on**.
The eight other switches default to **off**. These options keep the primary ray budget unchanged.

Use live `ProjectSettings` keys under
`rendering/global_illumination/amd_gi/improvements/`:

| Key | Practical effect | Tradeoff |
| --- | --- | --- |
| `multibounce_estimator` | 0 original, 1 average actual traces including misses, 2 also weight history by the number of new samples. All require `multibounce`. | The original can become much brighter as the tracing probability falls. The corrected modes can expose underlit surfaces. Check dark corners against a reference before authoring compensation. |
| `coherent_denoising` | Experimental. Repeated changes in the same direction shorten the final diffuse filter locally. Requires the diffuse denoiser. | Persistent noise can imitate real lighting changes. No extra rays or history allocation. Does not speed up the world cache. |
| `responsive_history` | Repeated lighting changes replace stale bounce sooner. Stable regions recover longer history. | Mistaking sampling noise for change can increase noise. Extra cache bandwidth and 22 MiB metadata, or 44 MiB with multibounce, at default capacity. No extra rays. |
| `sustained_response` | Experimental. Requires `responsive_history`. Confirms repeated changes sooner on first-bounce surfaces and well-sampled probes. | No extra rays or buffers beyond responsive history. Brief GI-enabled flashes can peak higher. Check static shimmer and moving lights. |
| `faster_diffuse_filter` | Requires `coherent_denoising`. Gives the latest diffuse light more weight during a sustained change without widening blur. | Can make transitions more abrupt. The last part of a fade can take longer. |
| `probe_freshness` | Requires `responsive_history`. Reduces the influence of older neighbors when a screen probe confirms a change. | Can make brief indirect flashes brighter. |
| `preserve_cache_detail` | Requires `responsive_history`. Keeps fine cache detail during first-bounce updates with multiple hits. Independently switchable. | Can retain noise or amplify a short flash. Compare both positions of a moving beam. |
| `demand_scheduling` | Spend the existing probe-update budget on missing, changing, or overdue regions. | More selection work; different rays can cost different amounts. Does not increase spatial resolution. Change priority uses `responsive_history`; coverage and age priority work independently. |
| `cache_transitions` | Blend fine lighting into its immediate coarser estimate near the sample threshold. | Detail appears earlier and more gradually, potentially admitting noise or blur. No extra persistent storage or rays. Does not fix transitions between world-cell size levels. |
| `retain_history_on_emitter_transitions` | Keep settled GI when a mesh briefly starts or stops emitting in a scene with a powered directional, omni, or spot light. Sky-only and sole-emitter scenes keep the original reset. | The indirect flash can appear weaker or linger. With light resampling enabled, a simultaneous change to the ordinary light list can discard one frame of light selections. |

Switching any option resets GI history for a clean comparison. Toggling `responsive_history`
also resizes cache storage. Let these application costs settle before measuring.
For the original sampling comparison, set `improvements/multibounce_estimator` and
`near_field/sampling_mode` to 0 under `rendering/global_illumination/amd_gi/`
and turn off all nine improvement switches. GI disabled allocates/renders
none of this optional metadata or work.

```gdscript
const GI_IMPROVEMENTS := "rendering/global_illumination/amd_gi/improvements/"
ProjectSettings.set_setting(GI_IMPROVEMENTS + "responsive_history", true)
```

For moving-light tests enable `responsive_history`, `coherent_denoising`
and `sustained_response`. Compare `faster_diffuse_filter` and `probe_freshness`
separately or together. Toggle `preserve_cache_detail` separately and let
history settle after each change. All three work with the existing ray budget
and buffers. They apply to indirect lighting generally. No light tag is needed.

For a fire cue that should not boost bounce, set the light's
`light_indirect_energy` to zero, keep its direct light, and put visual glow
on a separate transparent additive mesh with GI and shadow casting disabled.
Changing opaque emission can still affect screen feedback.

For raw diagnosis use native resolution with AA and VBAO off, quarter sampling,
and the GI denoiser on. Prefer native DLAA for resolved visual comparisons.
Record the actual upscaler and keep exposure and timing consistent.

In the RTX 5090 room test, the filter and freshness options together
shortened the side wall's halfway response from 24 to 15 rendered frames.
Cache detail helped on the MP5 and had little impact on that wall.
A separate trial that redirected updates toward the flashlight cone slowed
the return of bounce on the MP5 and was removed.
