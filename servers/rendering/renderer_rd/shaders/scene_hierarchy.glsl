#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8) in;

layout(set = 0, binding = 0) uniform sampler2D depth_texture;
layout(set = 0, binding = 1, std430) restrict buffer Hierarchy {
	float depths[];
}
hierarchy;

layout(push_constant, std430) uniform Params {
	uvec2 source_size;
	uint source_base;
	uint dest_base;
}
params;

float fetch_depth(uvec2 pos) {
	pos = min(pos, params.source_size - 1u);
	if (params.dest_base == 0u) {
		return texelFetch(depth_texture, ivec2(pos), 0).r;
	}
	return hierarchy.depths[params.source_base + pos.y * params.source_size.x + pos.x];
}

void main() {
	uvec2 dst = gl_GlobalInvocationID.xy;
	uvec2 size = (params.source_size + 1u) >> 1u;
	if (any(greaterThanEqual(dst, size))) {
		return;
	}
	uvec2 src = dst * 2u;
	// Reversed Z. A clear pixel (zero) must prevent the entire tile from hiding geometry.
	float a = min(fetch_depth(src), fetch_depth(src + uvec2(1, 0)));
	float b = min(fetch_depth(src + uvec2(0, 1)), fetch_depth(src + uvec2(1, 1)));
	hierarchy.depths[params.dest_base + dst.y * size.x + dst.x] = min(a, b);
}
