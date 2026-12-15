#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec4 position_visible;
layout(location = 0) flat out float visible;

layout(push_constant, std430) uniform Params {
	mat4 local_to_clip;
}
params;

void main() {
	gl_Position = params.local_to_clip * vec4(position_visible.xyz, 1.0);
	visible = position_visible.w;
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) flat in float visible;
layout(location = 0) out float mask;

void main() {
	mask = visible;
}
