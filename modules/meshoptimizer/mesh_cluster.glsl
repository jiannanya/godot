#[vertex]

#version 450

#VERSION_DEFINES

layout(set = 0, binding = 0, std430) restrict readonly buffer PagePool {
	uint words[];
}
pages;

layout(push_constant, std430) uniform Params {
	mat4 clip_from_local;
	uint base;
	uint vertex_count;
	uint pad0;
	uint pad1;
}
params;

layout(location = 0) out vec3 position;

void main() {
	uint start = params.base + 4u;
	uint index = pages.words[start + 3u * params.vertex_count + uint(gl_VertexIndex)];
	uint v = start + 3u * min(index, params.vertex_count - 1u);
	position = uintBitsToFloat(uvec3(pages.words[v], pages.words[v + 1u], pages.words[v + 2u]));
	gl_Position = params.clip_from_local * vec4(position, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec3 position;
layout(location = 0) out vec4 color;

void main() {
	vec3 normal = normalize(cross(dFdx(position), dFdy(position)));
	color = vec4(abs(normal), 1.0);
}
