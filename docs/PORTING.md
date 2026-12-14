# GodotRT • 4.8 integration

Start independent feature branches at upstream `4.8-stable` (`6b1d9928da`). Keep feature code, editor help and focused documentation on that branch. Combine reviewed features on `integration/4.8`. Keep cross-feature fixes and this index on integration. For a feature with a shared prerequisite, branch from that prerequisite and integrate it once.

| Branch | Rebuild notes | Integration check |
| --- | --- | --- |
| `feature/4.8-screen-space-shadows` | [Directional contacts](internals/screen-space-shadows.md) | The optional caster pass still writes normal/roughness. Run contact work after directional light allocation. |
| `feature/4.8-vbao` | [Ambient occlusion](internals/ambient-occlusion.md) | Use the resolved normal/roughness texture. Keep the SSIL depth path and one writer for final SSAO. |

When updating either branch, review the Forward+ prepass, pre-opaque order, SSEffects, project settings and XML together. Compile both feature and integration targets. Check both effects independently and together, including restricted casters, MSAA and switching AO methods. Keep the [portable guide](../GodotForkDocs/FORK_GUIDE.md) limited to features already integrated.
