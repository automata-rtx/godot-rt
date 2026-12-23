"""Compile the 4.8 GI pass matrix without launching the editor. Requires glslang on PATH."""

import concurrent.futures
import functools
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

SHADERS = Path(__file__).resolve().parents[3] / "servers/rendering/renderer_rd/shaders"
# Stand-in for the generated material switch, preserving its GPU interface.
GLOBALS = '''
GISourceMaterial gi_source_material_filtered(uint instance, uint primitive, vec2 barycentrics, bool front_face, float lod, bool filtered) {
 gi_source_lod = lod;
 gi_source_filtered = filtered;
 switch (gi_sources.data[instance].info.x) {
 default: return GISourceMaterial(vec4(1), vec4(0), vec4(1,1,0,0));
 }
}
GISourceMaterial gi_source_material(uint instance, uint primitive, vec2 barycentrics, bool front_face, float lod) {
 return gi_source_material_filtered(instance, primitive, barycentrics, front_face, lod, false);
}
'''

FORWARD = """
#define MAX_ROUGHNESS_LOD 7.0
#define SDFGI_OCT_SIZE 6
#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8
#define MAX_LIGHTMAP_TEXTURES 8
#define MAX_LIGHTMAPS 8
#define MATERIAL_UNIFORM_SET 3
#define SPECULAR_SCHLICK_GGX
#define DIFFUSE_BURLEY
"""


@functools.cache
def expand(path):
    return re.sub(
        r'^\s*#include "([^"]+)"\s*$',
        lambda match: expand(path.parent / match[1]),
        path.read_text(encoding="utf-8"),
        flags=re.M,
    )


def variants():
    for name in ("rtgi_validation", "rt_material_expand", "rt_gi_emitters", "amd_gi_environment"):
        yield name, "comp", ""
    yield "amd_gi_environment", "comp", "CONVERT_OCTMAP"
    for name in ("gtao_prefilter", "gtao_gather"):
        yield name, "comp", ""
    for mode in ("MODE_DENOISE", "MODE_UPSAMPLE"):
        yield "gtao_filter", "comp", mode
    for mode in (
        "READ_COUNT=2", "READ_COUNT=3", "READ_COUNT=4",
        "READ_COUNT=2 SAMPLE_COUNT=32 FADE_OUT_SAMPLES=5",
        "READ_COUNT=2 SAMPLE_COUNT=60 FADE_OUT_SAMPLES=8",
        "READ_COUNT=3 SAMPLE_COUNT=96 FADE_OUT_SAMPLES=12",
    ):
        yield "screen_space_contact_shadows", "comp", mode
    for i in range(60):
        if i not in (54, 59):
            yield "amd_gi", "comp", f"AMD_GI_PASS={i}"
        if i != 59:
            yield "amd_gi", "comp", (
                f"AMD_GI_PASS={i} AMD_GI_DIAGNOSTIC_REFLECTION AMD_GI_DIAGNOSTIC_HITS"
                " AMD_GI_DIAGNOSTIC_SOURCE AMD_GI_VALIDATE_LIGHT_GRID"
            )
        if i in (7, 8, 10, 13, 18, 27, 31, 32, 36, 37, 39, 41, 59):
            yield "amd_gi", "comp", f"AMD_GI_PASS={i} AMD_GI_REGIONAL_BATCH"
    for flags in ("", "UBERSHADER", "TEXTURE_STREAMING UV_USED STREAMING_LOD_USED", "USE_DOUBLE_PRECISION"):
        for motion in ("", "MOTION_VECTORS GI_PREVIOUS_POSITION"):
            mode = f"MODE_RENDER_DEPTH MODE_RENDER_NORMAL_ROUGHNESS MODE_RENDER_SSCS_CASTER {motion} {flags}"
            for stage in ("vert", "frag"):
                yield "scene_forward_clustered", stage, mode
    for mode in (
        "", "USE_MULTIVIEW", "MODE_RENDER_DEPTH MODE_RENDER_MATERIAL", "MODE_RENDER_DEPTH MODE_RENDER_SDF",
        "MODE_RENDER_DEPTH MODE_RENDER_NORMAL_ROUGHNESS MOTION_VECTORS GI_PREVIOUS_POSITION",
        "MODE_RENDER_DEPTH MODE_RENDER_NORMAL_ROUGHNESS MOTION_VECTORS GI_PREVIOUS_POSITION UBERSHADER",
        "MODE_RENDER_DEPTH MODE_RENDER_MATERIAL NORMAL_USED TANGENT_USED UV_USED COLOR_USED",
        "USE_VERTEX_LIGHTING", "GI_FEEDBACK", "GI_FEEDBACK USE_LIGHTMAP", "GI_FEEDBACK MODE_UNSHADED",
        "GI_FEEDBACK USE_VERTEX_LIGHTING", "GI_FEEDBACK USE_VERTEX_LIGHTING USE_LIGHTMAP UBERSHADER",
        "GI_FEEDBACK SHADOWS_DISABLED", "GI_FEEDBACK MODE_SEPARATE_SPECULAR MOTION_VECTORS",
        "GI_FEEDBACK MODE_SEPARATE_SPECULAR MODE_UNSHADED", "GI_FEEDBACK MOTION_VECTORS UBERSHADER",
        "GI_FEEDBACK TEXTURE_STREAMING UV_USED STREAMING_LOD_USED",
        "GI_FEEDBACK TEXTURE_STREAMING TEXTURE_STREAMING_DEPTH_PREPASS UV_USED MOTION_VECTORS",
        "GI_FEEDBACK USE_DOUBLE_PRECISION", "GI_FEEDBACK LIGHT_TRANSMITTANCE_USED",
    ):
        for stage in ("vert", "frag"):
            yield "scene_forward_clustered", stage, mode


def command(source, binary):
    tool = shutil.which("glslangValidator") or shutil.which("glslang")
    if not tool:
        raise SystemExit("Install glslangValidator or glslang on PATH.")
    return [tool, "-V", "--target-env", "vulkan1.2", "-o", binary, source]


def check(job):
    name, stage, mode = job
    group = "effects" if stage == "comp" else "forward_clustered"
    shader = expand(SHADERS / group / (name + ".glsl"))
    marker = {"comp": "compute", "vert": "vertex", "frag": "fragment"}[stage]
    shader = shader.split(f"#[{marker}]", 1)[1].split("#[", 1)[0]
    if stage == "comp":
        shader = shader.replace("#GLOBALS", GLOBALS if name == "amd_gi" else "")
    else:
        shader = re.sub(r"^\s*#(?:MATERIAL_UNIFORMS|GLOBALS|CODE\s*:.*)\s*$", "", shader, flags=re.M)
    defines = "" if stage == "comp" else FORWARD
    defines += "".join("#define " + flag.replace("=", " ") + "\n" for flag in mode.split())
    shader = shader.replace("#VERSION_DEFINES", defines)
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / ("test." + stage)
        binary = Path(directory) / "test.spv"
        source.write_text(shader, encoding="utf-8")
        result = subprocess.run(command(source, binary), capture_output=True, text=True)
        if result.returncode or not binary.exists():
            log = result.stdout + result.stderr
            match = re.search(r":(\d+):", log)
            line = shader.splitlines()[int(match[1]) - 1] if match else ""
            return f"{job} {log[:300]} {line}"


def main():
    jobs = list(variants())
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        errors = [error for error in pool.map(check, jobs) if error]
    if errors:
        raise SystemExit(f"{len(errors)} failures\n" + "\n".join(errors[:6]))
    print(f"Compiled {len(jobs)} variants.")


if __name__ == "__main__":
    main()
