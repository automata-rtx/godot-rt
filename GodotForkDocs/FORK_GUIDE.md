# GodotRT • 4.8 integration

Use this guide only with the 4.8 integration build. Its current fork features are listed below. Read just the linked guide for the effect being changed. Keep the `features` folder with this file if copying to a project.

- [Visibility bitmask ambient occlusion (VBAO)](features/ambient-occlusion.md) adds contact shading from visible surfaces. Enable SSAO on the Environment and select Ground Truth.
- [Screen-space contact shadows](features/screen-space-shadows.md) add fine directional-light shadows. Use the 4.8 contact shadow settings and the per-light controls.

Both use Forward+. Test them separately before combining them to judge darkness. They share depth and normals, with independent outputs. Neither requires hardware ray tracing. AMD GI, RT shadows and HybridPiP are still outside this build. Keep projects that depend on those features on the existing fork until their ports are ready.
