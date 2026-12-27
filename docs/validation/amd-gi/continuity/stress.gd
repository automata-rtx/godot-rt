extends Node

# Pass -- fail for a single failed replacement and automatic retry, or
# -- textures for only the two texture-capacity crossings and RID churn.
# -- prewarm holds near the first limit and checks proactive publication.
const RESERVE = "rendering/global_illumination/amd_gi/material_texture_reserve"
const INJECT = "GODOT_AMD_GI_FAIL_MATERIAL_PIPELINE"
const BASE = """shader_type spatial;
uniform sampler2D paint : source_color, filter_nearest;
void fragment() { ALBEDO = texture(paint, UV).rgb; }
"""
const CUTOUT = """shader_type spatial;
uniform sampler2D paint : source_color, filter_nearest;
void fragment() {
	vec4 tex = texture(paint, UV);
	ALBEDO = tex.rgb;
	ALPHA = tex.a;
	ALPHA_SCISSOR_THRESHOLD = 0.5;
	EMISSION = tex.rgb * 0.25;
}
"""
const LAYER = """shader_type spatial;
uniform sampler2DArray layers : filter_nearest;
void fragment() { ALBEDO = textureLod(layers, vec3(UV, 0.0), 0.0).rgb; }
"""
var view: Window
var stage: Node3D
var tiles: Array[MeshInstance3D] = []
var cube := BoxMesh.new()
var shared := Shader.new()
var started := Time.get_ticks_msec()
var inject := "fail" in OS.get_cmdline_user_args()
var seen_failure := false
var checking := false
var previous := ""
var phase := ""
var samples := 0
var pending := 0
var gaps := 0
var peak := 0
var errors := 0
var revision := -1
var last_frame := -1
var stale := 0
var crossings := {}

func _ready():
	process_mode = Node.PROCESS_MODE_ALWAYS
	view = get_tree().root
	view.content_scale_mode = Window.CONTENT_SCALE_MODE_DISABLED
	view.mode = Window.MODE_WINDOWED
	view.size = Vector2i(480, 288)
	view.scaling_3d_mode = Viewport.SCALING_3D_MODE_BILINEAR
	view.scaling_3d_scale = 1.0
	view.msaa_3d = Viewport.MSAA_DISABLED
	view.use_taa = false
	ProjectSettings.set_setting(RESERVE, 64) # Process only.
	OS.unset_environment(INJECT)
	cube.size = Vector3(0.205, 0.205, 0.065)
	shared.code = BASE
	run.call_deferred()

func _process(_delta):
	if Time.get_ticks_msec() - started > 300000:
		printerr("GI_STRESS watchdog ", phase)
		get_tree().quit(2)

func image_for(i: int) -> Image:
	var img := Image.create_empty(4, 4, false, Image.FORMAT_RGBA8)
	img.fill(Color.from_hsv(float(i % 151) / 151.0, 0.6, 0.8))
	img.fill_rect(Rect2i(0, 0, 2, 2), Color.TRANSPARENT)
	return img

func tile(program: Shader, texture: Texture, param := "paint") -> MeshInstance3D:
	var mat := ShaderMaterial.new()
	mat.shader = program
	mat.set_shader_parameter(param, texture)
	var body := MeshInstance3D.new()
	body.mesh = cube
	body.material_override = mat
	body.gi_mode = GeometryInstance3D.GI_MODE_DYNAMIC
	var i := tiles.size()
	body.position = Vector3(float(i % 16) - 7.5, 4.0 - floorf(i / 16.0), 0.0) * 0.23
	stage.add_child(body)
	tiles.push_back(body)
	return body

func grow(count: int):
	while tiles.size() < count:
		tile(shared, ImageTexture.create_from_image(image_for(tiles.size())))

func paint(i: int) -> Texture2D:
	return (tiles[i].material_override as ShaderMaterial).get_shader_parameter("paint")

func variant(n: int) -> Shader:
	var shader := Shader.new()
	shader.code = BASE.replace(".rgb;", ".rgb * 0.%d;" % n)
	return shader

func sample() -> Dictionary:
	await RenderingServer.frame_post_draw
	var s := RenderingServer.viewport_get_amd_gi_preparation_status(view.get_viewport_rid())
	samples += 1
	var fallback := int(s.get("fallback_count", -1))
	var ready := bool(s.get("ready", false))
	var rendering := bool(s.get("rendering", false))
	var state := str(s.get("state", "missing"))
	var current := int(s.get("rendered_frame", -1))
	var key := str([phase, state, ready, rendering, fallback, s.get("revision"),
		s.get("active_revision"), s.get("pending_revision"), s.get("material_textures_2d"),
		s.get("material_texture_capacity_2d"), s.get("active_texture_capacity_2d")])
	if key != previous:
		print("GI_STRESS ", Time.get_ticks_msec()-started, "ms #", samples, " ", phase, " ", s)
		previous = key
	if checking:
		if current <= last_frame:
			stale += 1
		if state == "failed":
			seen_failure = true
		if not ready:
			pending += 1
		if not rendering:
			gaps += 1
		peak = maxi(peak, fallback)
		if fallback < 0 or (ready and fallback > 0) or s.get("material_errors", 0) != 0:
			errors += 1
		if phase in ["grow65", "grow129"] and not ready:
			var live := int(s.get("material_textures_2d", -1))
			if live == int(s.get("active_texture_capacity_2d", -1)) + 1:
				crossings[live] = true
				if fallback != 1: errors += 1
	last_frame = current
	return s

func wait_for(label: String, count: int, changed := false, interrupt := false) -> bool:
	phase = label
	var start := Time.get_ticks_msec()
	var stable := 0
	while Time.get_ticks_msec() - start < (10000 if interrupt else 75000):
		var s := await sample()
		var rev := int(s.get("revision", -1))
		if s.get("material_textures_2d", -1) != count or (changed and rev <= revision):
			stable = 0
			continue
		if interrupt:
			if s.get("state") == "compiling" and not s.get("ready", false):
				return true
			continue
		if not s.get("ready", false):
			stable = 0
			continue
		stable += 1
		if stable == 4:
			if not s.get("rendering", false) or s.get("fallback_count", -1) != 0 or s.get("active_texture_capacity_2d", -1) < count:
				errors += 1
			revision = rev
			print("GI_STRESS settled ", label, " ms=", Time.get_ticks_msec()-start, " gaps=", gaps)
			return true
	printerr("GI_STRESS timeout ", label, " expected=", count, " prior_revision=", revision)
	get_tree().quit(2)
	return false

func warm() -> bool:
	checking = false
	stage = Node3D.new()
	add_child(stage)
	var world := WorldEnvironment.new()
	world.environment = Environment.new()
	stage.add_child(world)
	var camera := Camera3D.new()
	camera.position.z = 1.9
	stage.add_child(camera)
	camera.make_current()
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-28, 25, 0)
	stage.add_child(sun)
	var scenario := view.find_world_3d().scenario
	RenderingServer.scenario_set_amd_gi_preparation(scenario, [], true)
	grow(4)
	phase = "hold"
	for i in 3:
		await sample()
	RenderingServer.scenario_set_amd_gi_preparation(scenario, [tiles[0].material_override.get_rid()], false)
	if not await wait_for("warm", 4): return false
	checking = true
	RenderingServer.scenario_set_amd_gi_preparation(scenario, [], false)
	return true

func run():
	print("GI_STRESS start fail=", inject, " renderer=", RenderingServer.get_current_rendering_driver_name())
	if not await warm(): return
	if "limited" in OS.get_cmdline_user_args():
		grow(64)
		if not await wait_for("full",64): return
		grow(66)
		phase="device limit"
		var bounded:=0
		for i in 48:
			var snap:=await sample()
			if snap.get("state")=="capacity_limited" and snap.get("overflow") and snap.get("fallback_count")==2 and snap.get("pending_revision")==0:
				bounded+=1
		if bounded<40: errors+=1
		for i in 3:
			tiles.pop_back().queue_free()
		if not await wait_for("restored",63):return
		print("GI_STRESS bounded frames=",bounded)
		finish(true)
		return
	if "prewarm" in OS.get_cmdline_user_args():
		grow(58)
		if not await wait_for("pressure", 58): return
		var saw_build := false
		var begin := Time.get_ticks_msec()
		while Time.get_ticks_msec() - begin < 75000:
			var s := await sample()
			saw_build = saw_build or s.get("prewarming", false)
			if s.get("active_texture_capacity_2d", 0) >= 128: break
		if not saw_build: errors += 1
		grow(65)
		if not await wait_for("prewarmed65", 65): return
		if pending != 0 or peak != 0: errors += 1
		finish(false)
		return
	for count in [64, 65, 128, 129]:
		grow(count)
		if not await wait_for("grow%d" % count, count): return
	if not crossings.has(65) or not crossings.has(129): errors += 1
	tile(shared, paint(5))
	if not await wait_for("shared", 129): return
	tiles.pop_back().queue_free()
	for i in 8:
		tiles.pop_back().queue_free()
	if not await wait_for("delete", 121): return
	for i in 12:
		(tiles[i].material_override as ShaderMaterial).set_shader_parameter("paint", ImageTexture.create_from_image(image_for(i+32)))
	if not await wait_for("replace", 121): return
	if "textures" in OS.get_cmdline_user_args():
		finish(false)
		return
	if inject: OS.set_environment(INJECT, "once:last")
	var cutout := Shader.new()
	cutout.code = CUTOUT
	tile(cutout, paint(1))
	if not await wait_for("cutout_emissive", 121, true): return
	OS.unset_environment(INJECT)
	if inject != seen_failure: errors += 1
	var layered := Texture2DArray.new()
	var images: Array[Image] = [image_for(22), image_for(99)]
	if layered.create_from_images(images) != OK:
		get_tree().quit(2)
		return
	var typed := Shader.new()
	typed.code = LAYER
	tile(typed, layered, "layers")
	if not await wait_for("new_type", 121, true): return
	var edit := tile(variant(31), paint(0)).material_override as ShaderMaterial
	if not await wait_for("begin_edits", 121, true, true): return
	for n in range(32, 36):
		edit.shader = variant(n)
		edit.set_shader_parameter("paint", paint(n))
		await sample()
	if not await wait_for("edits_done", 121, true): return
	tile(variant(47), paint(3))
	if not await wait_for("replace_pending", 121, true, true): return
	checking = false
	# Keep a rendering camera while the geometry disappears. This exercises the
	# normal renderer release path without replacing the application's world.
	for body in tiles: body.queue_free()
	tiles.clear()
	for i in 5: await RenderingServer.frame_post_draw
	stage.queue_free()
	await get_tree().process_frame
	if not await warm(): return
	tile(variant(58), paint(3))
	if not await wait_for("quit_pending", 4, true, true): return
	finish(true)

func finish(require_pending: bool):
	var passed := gaps == 0 and stale == 0 and errors == 0 and (not require_pending or (peak > 0 and pending > 0))
	print("GI_STRESS ", "PASS" if passed else "FAIL", " samples=", samples, " unready=", pending,
		" gaps=", gaps, " fallback_peak=", peak, " failed_retry=", seen_failure, " errors=", errors,
		" stale=", stale, " crossings=", crossings.keys(), " ms=", Time.get_ticks_msec()-started)
	get_tree().quit(0 if passed else 1)
