# Shared GPU checks

These standalone SceneTree scripts require a Godot editor build and a Vulkan rendering device. Use a temporary Forward+ project, with a fresh process per test. They exercise local RenderingDevice operations independently of the lighting passes. They are not headless tests.

- `tlas_instance_upload_lifetime.gd` checks multiple submissions before GPU execution.
- `tlas_cpu_reuse.gd` checks updated instances against actual ray queries. Repeat with `GODOT_RT_VALIDATE_TLAS_REUSE=1` and separately with `GODOT_RT_DISABLE_TLAS_REUSE=1`.
- `compute_indirect_storage.gd` exercises overlapping indirect and storage use.
- `tlas_cpu_stress.gd` measures CPU submission including script conversion. GPU wait time is excluded. Set `RT_TLAS_STRESS_OUT` for a distinct report path per run.

For integrated rendering, `GODOT_RT_CPU_PROFILE=1` reports collection and submission costs. Use `GODOT_RT_VALIDATE_SHADOW_REUSE=1` and `GODOT_AMD_GI_VALIDATE_SCENE_CACHE=1` separately for correctness checks. Disable validation during timing.
