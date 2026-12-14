"""Offline Vulkan shader and host layout checks for the Godot 4.8 RT shadow branch."""

import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

SHADERS = Path(__file__).resolve().parents[3] / "servers/rendering/renderer_rd/shaders"
DEFINES = """
#define MAX_ROUGHNESS_LOD 7.0
#define MAX_SKY_LOD 7.0
#define SDFGI_OCT_SIZE 6
#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8
#define MAX_LIGHTMAP_TEXTURES 8
#define MAX_LIGHTMAPS 8
#define MATERIAL_UNIFORM_SET 3
#define SPECULAR_SCHLICK_GGX
#define DIFFUSE_BURLEY
"""


def expand(path):
    return re.sub(
        r'^\s*#include "([^"]+)"\s*$',
        lambda match: expand(path.parent / match[1]),
        path.read_text(encoding="utf-8"),
        flags=re.M,
    )


def validate(binary, path, variant):
    words = struct.unpack("<%dI" % (len(binary) // 4), binary)
    assert words[0] == 0x07230203
    names, members, offsets, bindings, sets, sizes, types, strides, arrays = {}, {}, {}, {}, {}, {}, {}, {}, {}
    i = 5
    while i < len(words):
        length, opcode = words[i] >> 16, words[i] & 65535
        assert length > 0
        a = words[i + 1 : i + length]
        if opcode in (5, 6):  # OpName and OpMemberName.
            data = a[1 if opcode == 5 else 2 :]
            name = struct.pack("<%dI" % len(data), *data).split(b"\0")[0].decode()
            if opcode == 5:
                names[a[0]] = name
            else:
                members[a[:2]] = name
        elif opcode in (21, 22):  # Scalar types.
            sizes[a[0]] = a[1] // 8
        elif opcode in (23, 24) and a[1] in sizes:  # Vectors and column-major matrices in these push blocks.
            sizes[a[0]] = sizes[a[1]] * a[2]
        elif opcode in (28, 29):
            arrays[a[0]] = a[1]
        elif opcode == 30:
            types[a[0]] = a[1:]
        elif opcode == 71 and a[1] in (6, 33, 34):
            {6: strides, 33: bindings, 34: sets}[a[1]][a[0]] = a[2]
        elif opcode == 72 and a[2] == 35:
            offsets[a[:2]] = a[3]
        i += length

    def layout(block):
        return {members[k]: off for k, off in offsets.items() if names.get(k[0]) == block}

    actual = {(sets[key], index) for key, index in bindings.items()}
    if path.startswith("effects/"):
        count, size = {"trace": (7, 120), "temporal": (10, 116), "atrous": (10, 48)}[path.split("_")[-1].split(".")[0]]
        assert actual == {(0, n) for n in range(count)}, (path, actual)
        end = max(off + sizes[types[key[0]][key[1]]] for key, off in offsets.items() if names.get(key[0]) == "Params")
        assert end == size, (path, end)
    elif "MODE_RENDER_SDF" not in variant:
        for block, stride, expected in [
            ("LightData", 224, {"rt_slot": 88, "shadow_map_opacity": 92, "shadow_matrix": 112}),
            ("DirectionalLightData", 480, {"rt_slot": 64, "shadow_map_opacity": 68, "rt_caster_mask": 84,
                                           "rt_softshadow_angle": 88, "sscs_index": 92, "shadow_matrix1": 192}),
        ]:
            found = layout(block)
            assert expected.items() <= found.items(), (path, block, found)
            assert stride in {value for key, value in strides.items() if names.get(arrays[key]) == block}, (block, strides)
        if path.startswith("forward_clustered"):
            assert {(1, 39), (1, 40)} <= actual
        if path.startswith("environment"):
            assert ((2, 0) in actual) == ("USE_RAYTRACED_SHADOWS" in variant)



def variants():
    for stage in ("trace", "temporal", "atrous"):
        yield f"effects/rt_shadow_{stage}.glsl", "comp", ""
    for ray in ("", "USE_RAYTRACED_SHADOWS"):
        for gi in ("", "ENABLE_SDFGI"):
            for flags in ("", "USE_VULKAN_MEMORY_MODEL", "NO_IMAGE_ATOMICS", "USE_VULKAN_MEMORY_MODEL NO_IMAGE_ATOMICS"):
                yield "environment/volumetric_fog_process.glsl", "comp", f"MODE_DENSITY {ray} {gi} {flags}"
    for mode in ("", "USE_LIGHTMAP", "USE_MULTIVIEW", "UBERSHADER", "USE_VERTEX_LIGHTING", "MODE_RENDER_DEPTH SHADOW_PASS"):
        yield "forward_mobile/scene_forward_mobile.glsl", "frag", mode
    for mode in (
        "", "USE_LIGHTMAP", "USE_LIGHTMAP USE_VERTEX_LIGHTING", "USE_MULTIVIEW", "MODE_UNSHADED", "SHADOWS_DISABLED",
        "LIGHT_TRANSMITTANCE_USED", "ALPHA_ANTIALIASING_EDGE_USED", "MODE_SEPARATE_SPECULAR", "UBERSHADER",
        "USE_OPAQUE_PREPASS", "MODE_RENDER_DEPTH SHADOW_PASS", "MODE_RENDER_DEPTH MODE_RENDER_SDF",
        "MODE_RENDER_DEPTH MODE_RENDER_NORMAL_ROUGHNESS", "USE_DOUBLE_PRECISION", "USE_LIGHTMAP USE_MULTIVIEW UBERSHADER",
    ):
        yield "forward_clustered/scene_forward_clustered.glsl", "frag", mode


def compile_shader(source, binary):
    tool = shutil.which("glslangValidator") or shutil.which("glslang")
    if not tool:
        raise SystemExit("Install glslangValidator or glslang on PATH.")
    subprocess.run([tool, "-V", "--target-env", "vulkan1.2", "-o", binary, source], check=True)


def main():
    if not __debug__:
        raise SystemExit("Run without -O to enable layout checks.")
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / "shader.spv"
        for count, (path, stage, mode) in enumerate(variants(), 1):
            source = Path(directory) / ("shader." + stage)
            marker = "#[fragment]" if stage == "frag" else "#[compute]"
            text = expand(SHADERS / path).split(marker, 1)[1]
            text = re.sub(r"^\s*#(?:MATERIAL_UNIFORMS|GLOBALS|CODE\s*:.*)\s*$", "", text, flags=re.M)
            defines = DEFINES + "".join(f"#define {name}\n" for name in mode.split())
            source.write_text(text.replace("#VERSION_DEFINES", defines), encoding="utf-8")
            try:
                compile_shader(source, binary)
                validate(binary.read_bytes(), path, mode)
            except Exception:
                print(f"Failed {path} {mode}")
                raise
        print(f"Passed {count} shader variants and SPIR-V layout checks.")


if __name__ == "__main__":
    main()
