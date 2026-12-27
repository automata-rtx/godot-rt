#!/usr/bin/env python3
"""Check the fork's Forward+ interfaces, including slots used by Godot 4.8 stable."""

import re
from pathlib import Path

RD = Path(__file__).resolve().parents[2] / "servers/rendering/renderer_rd"


def _source(path: Path) -> str:
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", path.read_text(encoding="utf-8"), flags=re.S)


def _flags(source: str, prefix: str) -> dict[str, int]:
    result: dict[str, int] = {}
    for name, bit in re.findall(rf"\b({prefix}\w+)\s+(?:=\s*)?\(?1u?\s*<<\s*(\d+)", source):
        if name in result or int(bit) in result.values():
            raise ValueError(f"Forward+ duplicate flag or bit: {name} at bit {bit}")
        result[name] = int(bit)
    return result


def _check_flags(host: str, shader: str, prefix: str, required: dict[str, int]) -> dict[str, int]:
    cpu = _flags(host, prefix)
    gpu = _flags(shader, prefix)
    for name in cpu.keys() | gpu.keys() | {prefix + key for key in required}:
        bit = cpu.get(name)
        if bit is None or bit != gpu.get(name) or bit != required.get(name[len(prefix) :], bit):
            raise ValueError(
                f"Forward+ incompatible {name}: C++ bit {bit}, GLSL bit {gpu.get(name)}. Check 4.8 reservations."
            )
    return cpu


def _fields(source: str, block: str) -> list[str]:
    match = re.search(rf"\b{block}\s*\{{([^{{}}]*)\}}", source.replace("= {}", ""))
    if not match:
        raise ValueError(f"Missing or unsupported raytracing layout: {block}")
    return [" ".join(field.split()) for field in match[1].split(";") if field.strip()]


def _check_layout(cpu: str, struct: str, gpu: str, block: str) -> None:
    # Only the tightly packed records used here. C++ static_asserts separately
    # guard compiler padding. Reject unknown declarations instead of skipping.
    host = _fields(cpu, "struct " + struct)
    expected = []
    for declaration in _fields(gpu, block):
        field = re.fullmatch(r"(?:mediump )?(\w+) (\w+)", declaration)
        if not field:
            raise ValueError(f"Unsupported {block} field: {declaration}")
        kind, name = field.groups()
        if block == "struct LightData":
            name = {"cone_attenuation": "inv_spot_attenuation", "cone_angle": "cos_spot_angle"}.get(name, name)
        if block == "struct Light" and name == "padding":
            name = "identity"  # GI light remapping uses these words only on the CPU.
        vector = re.fullmatch(r"([iu]?)vec([234])", kind)
        extent = ""
        if vector:
            kind = {"": "float", "i": "int", "u": "uint"}[vector[1]]
            extent = f"[{vector[2]}]"
        elif kind == "mat4":
            kind, extent = "float", "[16]"
        kind = {"bool": "uint32_t", "uint": "uint32_t", "int": "int32_t"}.get(kind, kind)
        expected.append(f"{kind} {name}{extent}")
    if "float shadow_matrices[4][16]" in host:
        i = host.index("float shadow_matrices[4][16]")
        host[i : i + 1] = [f"float shadow_matrix{j}[16]" for j in range(1, 5)]
    if host != expected:
        raise ValueError(f"Raytracing {struct} layout differs from {block}: C++ {host}, expected {expected}")


def _resources(shader: str, group: int) -> dict[int, str]:
    slots = {}
    for layout, declaration in re.findall(r"layout\s*\(([^)]*)\)\s*([^;{]+)[;{]", shader):
        if not re.search(rf"\bset\s*=\s*{group}\b", layout):
            continue
        match = re.search(r"\bbinding\s*=\s*(\d+)\b", layout)
        if not match or int(match[1]) in slots:
            raise ValueError(f"Missing or duplicate raytracing binding: {layout}")
        slots[int(match[1])] = " ".join(declaration.split())
    return slots


def _check_raytracing(rd: Path) -> None:
    effects = rd / "shaders/effects"
    transport = _source(effects / "rt_gi_transport_inc.glsl")
    _check_layout(_source(rd / "environment/rt_gi_scene.h"), "LightData", transport, "struct Light")
    scene = _source(rd / "environment/rt_gi_scene.cpp")
    slots = _resources(transport, 0)
    for slot, kind, rid, declaration in (
        (0, "ACCELERATION_STRUCTURE", "tlas", "accelerationStructureEXT scene"),
        (4, "STORAGE_BUFFER", "hit_buffer", "buffer Hits"),
        (5, "STORAGE_BUFFER", "light_buffer", "buffer Lights"),
    ):
        if f"UNIFORM_TYPE_{kind}, {slot}, {rid})" not in scene or not slots.get(slot, "").endswith(declaration):
            raise ValueError(f"AMD GI shared resource {rid} must use set 0 binding {slot}")

    source = _source(rd / "environment/rt_material_source.cpp")
    material = _source(effects / "rt_material_source_inc.glsl")
    slots = _resources(material, 1)
    if (
        sorted(slots) != list(range(14))
        or not slots[0].endswith("buffer GISources")
        or not slots[1].endswith("buffer GISourceGlobalUniforms")
        or not all(slots[i].startswith("uniform sampler ") for i in range(2, 14))
        or "UNIFORM_TYPE_STORAGE_BUFFER, 0, p_projection.direct ? context_buffer : p_projection.context_buffer" not in source
        or "UNIFORM_TYPE_STORAGE_BUFFER, 1, MaterialStorage::" not in source
        or "append_uniforms(r_uniforms, 2)" not in source
        or "itos(14 + int(array.type))" not in source
        or "UNIFORM_TYPE_TEXTURE, 14 + int(table.type)" not in source
        or "const Table &table = p_projection.layout.tables[i]" not in source
        or "const Table &array = p_layout.tables[i]" not in source
        or "index < table.capacity" not in source
    ):
        raise ValueError("AMD GI generated material set 1 disagrees with the native bindings")
    if (
        'renames["STREAMING_LOD"] = "gi_source_streaming_lod"' not in source
        or "float gi_source_streaming_lod;" not in material
        or "gi_source_streaming_lod = 32.0;" not in material
    ):
        raise ValueError("AMD GI needs a per-hit 4.8 STREAMING_LOD output")


def check_forward_plus(rd: Path = RD) -> None:
    _check_raytracing(rd)
    forward = rd / "forward_clustered"
    shaders = rd / "shaders/forward_clustered"
    header = _source(forward / "render_forward_clustered.h")
    renderer = _source(forward / "render_forward_clustered.cpp")
    interface = _source(shaders / "scene_forward_clustered_inc.glsl")
    scene = _source(shaders / "scene_forward_clustered.glsl")

    _check_flags(
        _source(rd / "storage_rd/render_scene_data_rd.h"),
        _source(rd / "shaders/scene_data_inc.glsl"),
        "SCENE_DATA_FLAGS_",
        {"IN_ALPHA_PASS": 9, "USE_TRIANGLE_MATERIAL": 10},
    )
    effects = _check_flags(
        header,
        interface,
        "SCREEN_SPACE_EFFECTS_FLAGS_",
        {
            "USE_SSAO": 0,
            "USE_SSIL": 1,
            "USE_SSR": 2,
            "RESOLVE_SSR": 3,
            "USE_SSCS": 4,
            "USE_RT_REFLECTIONS": 5,
            "FADE_SSCS": 6,
        },
    )
    if any(8 <= bit < 16 for bit in effects.values()):
        raise ValueError("Forward+ screen effect overlaps the AMD GI debug selector in bits 8–15")

    # Feedback must leave upstream contacts and texture streaming intact.
    slots: dict[int, list[str]] = {}
    for layout, declaration in re.findall(r"layout\s*\(([^)]*)\)\s*([^;{]+)[;{]", interface + scene):
        if not re.search(r"\bset\s*=\s*1\b", layout):
            continue
        match = re.search(r"\bbinding\s*=\s*(\d+)\s*(?:,|$)", layout)
        if match:
            slots.setdefault(int(match[1]), []).append(" ".join(declaration.split()))

    render_pass = renderer.partition("RID RenderForwardClustered::_setup_render_pass_uniform_set(")[2].partition("\n}")[
        0
    ]
    bindings = re.findall(r"\.binding\s*=\s*(\w+)\s*;|RD::Uniform\(\s*RD::\w+,\s*(\w+)\s*,", render_pass)
    host_slots = [assignment or constructor for assignment, constructor in bindings]
    for symbol, declaration in {
        "BINDING_GI_FEEDBACK_LIGHTS": "readonly buffer GIFeedbackLights",
    }.items():
        definitions = re.findall(rf"\b{symbol}\s*=\s*(\d+)\b", header)
        if len(definitions) != 1 or host_slots.count(symbol) != 1:
            raise ValueError(f"Forward+ expects one definition and one render-pass binding for {symbol}")
        slot = int(definitions[0])
        if str(slot) in host_slots:
            raise ValueError(f"Forward+ C++ render pass already uses set 1 binding {slot} reserved for {symbol}")
        if slot < 39 or slots.get(slot) != [declaration]:
            raise ValueError(
                f"Forward+ set 1 binding {slot} for {symbol} conflicts with 4.8 or GLSL: {slots.get(slot)}"
            )

    for slot, declaration in ((39, "uniform texture2D rt_shadow_mask"), (40, "uniform utexture2D rt_shadow_index")):
        if host_slots.count(str(slot)) != 1 or slots.get(slot) != [declaration]:
            raise ValueError(f"Forward+ RT shadows require set 1 binding {slot} for {declaration}")

    # The two depth variants must agree on all other outputs when the caster mask is enabled.
    if (
        "layout(location = 1) out float sscs_caster;" not in scene
        or "layout(location = 2) out vec2 motion_vector;" not in scene
    ):
        raise ValueError("Contact caster and velocity must occupy prepass locations 1 and 2")
    versions = _source(forward / "scene_shader_forward_clustered.h")
    depth_ids = re.findall(r"SHADER_VERSION_DEPTH_PASS\w*\s*=\s*(\d+);", versions)
    compiler = _source(forward / "scene_shader_forward_clustered.cpp")
    depth_modes = re.findall(r"VariantDefine\([^\n]*?#define MODE_RENDER_DEPTH\\n([^\n]*)", compiler)
    if list(map(int, depth_ids)) != list(range(len(depth_modes))):
        raise ValueError("Forward+ depth shader indices must match the ordered variants before the color pass")
    for name, restricted in (("WITH_GI_MOTION", False), ("WITH_GI_MOTION_SSCS_CASTER", True)):
        index = re.search(rf"SHADER_VERSION_DEPTH_PASS_{name}\s*=\s*(\d+);", versions)
        if not index:
            raise ValueError(f"Missing Forward+ depth version {name}")
        mode = depth_modes[int(index[1])]
        if (
            "GI_PREVIOUS_POSITION" not in mode
            or "MOTION_VECTORS" not in mode
            or ("MODE_RENDER_SSCS_CASTER" in mode) != restricted
        ):
            raise ValueError(f"Forward+ depth variant {name} does not match its framebuffer")

    outputs = ("gi_previous_position", "gi_geometry_normal", "gi_primary_material", "gi_shading_normal", "gi_roughness")
    for location, name in enumerate(outputs, 3):
        if not re.search(rf"layout\(location = {location}\) out (?:vec4|float) {name};", scene):
            raise ValueError(f"AMD GI attachment {location} must carry {name}")
    if "layout(location = 3) out vec4 gi_feedback;" not in scene:
        raise ValueError("GI feedback must follow color, specular and velocity")

    # LightStorage packs the feedback multipliers by type even for direct-only lights.
    vertex, fragment = scene.split("#[fragment]", 1)
    for stage, code, axes in (("vertex", vertex, "yzx"), ("fragment", fragment, "xyzw")):
        reads = re.findall(r"gi_feedback_lights\.offsets\.([xyzw])\s*\+\s*(light_index|i)\b", code)
        expected = [(axis, "i" if axis == "x" else "light_index") for axis in axes]
        if reads != expected:
            raise ValueError(f"Forward+ {stage} GI light reads must match LightStorage order and indices {expected}")

    # These interpolators bridge the vertex and fragment versions of the GI feedback shader.
    start = re.search(r"actions\.base_varying_index\s*=\s*(\d+)", compiler)
    if not start or int(start[1]) <= 16:
        raise ValueError("Forward+ user varyings overlap GI feedback at locations 15 and 16")
    for slot, name in ((15, "gi_diffuse_light_interp"), (16, "gi_specular_light_interp")):
        declarations = re.findall(rf"layout\s*\(location\s*=\s*{slot}\)\s*([^;]+);", scene)
        if [" ".join(d.split()) for d in declarations] != [f"out vec4 {name}", f"in vec4 {name}"]:
            raise ValueError(f"Forward+ varying location {slot} must connect both stages of {name}")


if __name__ == "__main__":
    check_forward_plus()
