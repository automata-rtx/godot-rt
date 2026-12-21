# AMD GI lighting lab and game follow-up

## Deferred game integration after engine validation

The project has not adopted these flash changes. Keep the lab separate from the live game.

1. Set the OmniLight3D in `features/weapons/muzzle_flash.tscn` to
   `light_indirect_energy = 0.0` and set the transparent flare mesh to
   `GI_MODE_DISABLED`. Preserve direct energy, visibility-based lifetime,
   zero light size and shadow casting. The current Glock, MP5 and AK wrappers
   have muzzle markers without this optional flash. Check actual instancing
   when integrating weapon effects.
2. In `levels/convo_encounter/stranger.gd` and `stranger.tscn`, replace the
   firing-time opaque material swap (`FiringYellow`) with a separate purely
   visual effect. Keep the underlying gun's material and GI participation stable.
   An additive transparent overlay with GI disabled is a candidate. Keep any
   flash light direct-only. Merely disabling geometry transport cannot prevent
   opaque emission from reaching previous-frame feedback.
3. Compare stationary, moving and repeated fire with a flashlight on, then in a
   dark room. Verify visible direct illumination, shadow behavior, ordinary
   light contributions, stable GI light counts and no persistent indirect trail.
   Check any other NPC firing implementation separately.

## Defaults for new quality comparisons

- Use 256 fixed Cycles samples for the lighting reference. Use 384 for fine recesses, dim indirect light or differences close to the noise level. Check convergence before attributing small differences to the engine. Keep the same light paths, exposure and materials across runs. Direct and object masks can retain four samples.
- Prefer native DLAA for visual comparisons. Set `scaling_3d_mode = Viewport.SCALING_3D_MODE_DLSS` and `scaling_3d_scale = 1.0`. Disable separate AA and frame generation. Verify the active backend and resolution, warm up history, then capture the resolved viewport. Report any fallback.
- Use the pre-resolve linear buffer and fixed, unjittered pixels for raw energy, motion and noise measurements where temporal AA would change the quantity under test. Keep those separate from the DLAA visual pair. Test other scaling modes explicitly when relevant.
- Start with near-field mode 3 (default). Use 2 to isolate the cone correction and 0 for the original implementation.

## Reproducing the earlier lighting controls

The measurements below used 128-sample Cycles references and no AA in Godot.
The sandbox timings used the combined 4.8 renderer. The standalone AMD GI
branch uses native shadows and does not include Streamline or DLAA.

Use the local `fps-proto/.artifacts/bounce-lab` rig if available. The rig and
images are external to the engine repository. Match the 1280 × 800 neutral
Cycles setup, 35% matte guns, direct calibration, black environment and
the common eroded shadow mask. Enable dynamic GI on both subjects. Use
near-field 2, quarter-rate probes, multibounce on, reflections off, diffuse
hit feedback off, no AA or scaling. Compare 24 consecutive linear frames
after warmup at the same 256-frame phase. Measure viewport GPU time separately
without readback or GPU validators. Compare multibounce estimator 0 against 2 within one build.

| Mean shadow brightness | Original at 30% | Weighted at 30% | Weighted at 100% | Cycles 2 bounces | Cycles 8 bounces |
| --- | ---: | ---: | ---: | ---: | ---: |
| Glock slide | 0.23627 | 0.10776 | 0.10789 | 0.11379 | 0.12114 |
| MP5 sight | 0.14124 | 0.06981 | 0.06997 | 0.09341 | 0.10093 |

Changing the continuation budget no longer substantially changes the mean.
At one bounce the MP5 still measured 0.05769 versus 0.07523 in Cycles
with near-field mode 2. See the separate angle test below.
With side and floor only, the corrected slide at 30% measured 0.10318 against
0.11073 in Cycles. These numbers describe this lab, not an exposure target.

For flash tests use matched fresh histories, 64 frames, pulses on frames
8–10, 21–23 and 34–36. Read the raw AMD GI diffuse texture separately from
the composited HDR color. Use an otherwise identical no-flash control.
A sole direct-only light produced visible HDR and zero sampled indirect red.
With the sun, the final 27-frame mean indirect red changed by under 0.01%
relative to no flash. With camera motion and a spotlight it changed by under
0.05%. These are sampled lab values. Reflections and full gameplay still need
their own acceptance pass when the game-side changes are authorized.

## Near-field angle test

Use estimator 2 at 30% continuation. Compare near-field modes 2 and 3 to
isolate the cone correction. Mode 0 also changes sample placement. Reuse
the masks above. Match two diffuse bounces in Cycles for absolute error.
Eight bounces remain useful for judging the final appearance.

| Common shadow pixels | Mode 2 mean | Mode 3 mean | Cycles 2 mean | Mode 2 mean absolute error | Mode 3 mean absolute error |
| --- | ---: | ---: | ---: | ---: | ---: |
| MP5 sight | 0.06973 | 0.09795 | 0.09341 | 0.02426 | 0.00771 |
| MP5 receiver | 0.07584 | 0.10077 | 0.09721 | 0.02225 | 0.00683 |
| Glock slide | 0.10763 | 0.11964 | 0.11379 | 0.00915 | 0.00708 |
| Glock oblique | 0.08149 | 0.11327 | 0.10868 | 0.02758 | 0.00702 |
| Bench | 0.01840 | 0.02302 | 0.02658 | 0.00929 | 0.00568 |

Mode 3 improves all five whole masks, but overshoots the two-bounce
gun means by 4–5%. The MP5 sight at one bounce measured 0.08097.
Inspect recesses independently. In the darkest MP5 sight pixels (eight-bounce
Cycles below 0.04), mean absolute error against eight bounces rose from
0.00593 to 0.00912. Avoid inferring an exposure scale from an overall mean.

For motion track 512 points visible on the flat MP5 side in both cameras.
Interpolate the eye, target and horizontal FOV from Sight to Receiver and
back with a cosine over 96 intervals. Mean per-point temporal standard
deviation divided by that point's mean fell from 1.84% to 0.24%. Orbit an
open matte plane from 12 to 72 degrees and back as a control (7.88% to
0.27% in the center). A spotlight aimed at the return card from frames
16–127 still took 44 frames to reach half of the measured change in mode 3,
versus 45 in mode 2. Measure raw diffuse separately from visible flash color.

At 1920 × 1080 in a frozen Systems Sandbox preview with the textured MP5,
RT shadows, no grass and no frame generation, pooled viewport GPU medians
were 3.60 ms for both modes 2 and 3, and 1.92 ms for both with DLSS at 50%.
RTX 5090, four interleaved blocks of 64 frames per mode per scale after
preparation, reporting disabled during timing. Treat small differences as noise.
