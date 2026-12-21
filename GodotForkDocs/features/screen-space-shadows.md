# Screen-space contact shadows • 4.8

This effect extends Godot 4.8 Forward+ directional contact shadows. The standalone branch has no RT dependency. In the combined build contacts can complement a traced sun, including one without a supplementary shadow map. Check contact-only and combined results before increasing hardness.

## Quick setup

In Project Settings, open **Rendering → Lights and Shadows → Contact Shadow**. Show advanced settings if needed. Enable the effect, then enable **Shadow** and **Contact Shadows → Allow** (`shadow_contact_shadows_allow`) on the desired DirectionalLight3D. Multiple suns can contribute. Each costs a separate pass per view. Omni and spot lights are unsupported.

Only visible depth can block the light. Expect missing shadows when a blocker goes off screen or behind another object. Ordinary shadow maps still handle distance and offscreen geometry. Contact shadows darken direct sunlight. They do not change indirect lighting.

## Compare the options

All project keys below use `rendering/lights_and_shadows/contact_shadow/`. Change one at a time in the same view. The last column approximates the original 4.8 rendering behavior with contacts enabled.

| Setting | Default | Effect | 4.8 comparison |
|---|---|---|---|
| `enabled` | Off | Master switch | On |
| `compact_lengths` | On | Shorter searches reduce work and can lose distant contacts | Off |
| `shadow_length` | Medium (1) | Short / Medium / Long search 32 / 60 / 96 samples in compact mode or 63 / 127 / 191 otherwise | Medium |
| `thin_caster_hardness` | 0.35 | Strengthens single-pixel blockers such as blades. Reduce if edges crawl or look too dark | 0.0 |
| `restrict_casters` | On | Only geometry outside the normal mesh shadow caster set can block contacts | Off |
| `fade_with_light` | On | Follows the directional shadow distance and baked transition | Off |
| `surface_thickness` | 0.01 | Larger depth tolerance fills gaps but risks bleeding through objects | 0.01 |

Use the light's `shadow_contact_shadows_blur` separately. Zero removes stochastic softening. The default 1.0 adds noise that temporal AA can smooth. This is separate from thin-caster hardness. Reach depends on internal resolution, including upscaling.

**Restricted casters** are useful when other shadows already cover ordinary meshes. Visible non-shadow-casting geometry, including meshes with Cast Shadow Off, can still cast contact shadows. This is an instance-level classification. It does not detect missing individual surfaces, individual MultiMesh elements or a light's layer exclusions. MSAA, visible VoxelGI or multiview use unrestricted contacts. Orthographic cameras are supported.

## Moving from the older fork

The previous `screen_space_shadows/` settings are not read by this build. Copy enabled, restrict casters and thickness to the contact shadow group. Map quality to shadow length with compact lengths on and hardness to thin caster hardness. For a closer match to the old look, use hardness 1, thickness 0.005 and per-light blur 0. For lighter thin shadows, keep hardness 0.35 and try blur 0.4 with the same thickness. The comparison preset retains alignment and light-selection fixes.

For a runtime overlay call `ProjectSettings.set_setting()` with the full key. Changes apply on subsequent frames. The first use of restricted casters can compile a depth variant and allocate a one-byte-per-pixel target. Allow it to settle before timing. Avoid saving experimental values to the project.
