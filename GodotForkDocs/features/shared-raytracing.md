# Shared ray tracing • 4.8

This branch supplies geometry and GPU work for lighting features. By itself it renders standard Godot lighting. It has no RT shadow or AMD GI pass.

- Keep `rendering/lights_and_shadows/raytraced_shadows/enabled` off unless a feature build needs it. The default is false.
- Both consumers require this switch **before startup**, even if only GI will be active. Restart the editor and running game after changing it. A runtime toggle cannot add GPU access to mesh buffers already created.
- Use a Vulkan Forward+ build with hardware ray queries and buffer device addresses. The setting alone does not confirm that a consumer is present or active.
- Existing projects retain the original setting path. Use `integration/4.8` for both lighting features. On a standalone build check which consumer is actually included. Test a fresh process after changing the startup switch.
