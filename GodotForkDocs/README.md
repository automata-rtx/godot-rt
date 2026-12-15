# GodotRT 4.8 • Project documentation

**Copy [FORK_GUIDE.md](FORK_GUIDE.md) alone** into any project using the combined build. For agent discovery, add a line like this to the project's existing instructions, adjusting the filename if needed.

> For rendering, graphics settings, materials, level loading, cameras or exports, read the relevant section of FORK_GUIDE.md before changing code.

To keep more detail offline, copy the whole `GodotForkDocs` folder instead. Keep local build paths, player preferences and game-specific policies in the project.

| Task | Open only what you need |
| --- | --- |
| Contact shading and shadow migration | [VBAO](features/ambient-occlusion.md) · [Directional contacts](features/screen-space-shadows.md) |
| Startup, caster coverage and maps | [Shared RT](features/shared-raytracing.md) · [RT shadows](features/rt-shadows.md) |
| Indirect light, reflections, material limitations | [AMD GI](features/amd-gi.md) · [Loading screen](features/amd-gi-loading.md) |
| Runtime inspection and tuning | [Debug views](features/amd-gi-debug.md) · [Tuning](features/amd-gi-tuning.md) · [Optional algorithms](features/amd-gi-improvements.md) |
| Upscaling, frame generation and UI | [DLSS](features/dlss.md) |
| Magnified regions, visibility masks and eye relief | [HybridPiP](features/hybrid-pip.md) |

For rebuilding the fork, start at `docs/PORTING.md` in the engine repository.
