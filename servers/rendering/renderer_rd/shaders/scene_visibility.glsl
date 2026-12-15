#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 64) in;

// Persistent world-space records. Visible indices refer to the current pass' instance table.
struct ObjectData {
	vec3 center;
	float scale;
	vec3 half_extent;
	float pad;
	vec4 center_low;
};

struct Command {
	uint element_count;
	uint instance_count;
	uint first;
	uint vertex_offset;
	uint first_instance;
	uint visible_base;
	float edge_length;
	uint pad;
};

layout(set = 0, binding = 0, std430) restrict readonly buffer Objects {
	ObjectData data[];
}
objects;
layout(set = 0, binding = 1, std430) restrict readonly buffer Candidates {
	uvec4 data[];
}
candidates;
layout(set = 0, binding = 2, std430) restrict buffer Commands {
	Command data[];
}
commands;
layout(set = 0, binding = 3, std430) restrict writeonly buffer Visible {
	uint ids[];
}
visible;
layout(set = 0, binding = 4, std430) restrict readonly buffer Hierarchy {
	float depths[];
}
hierarchy;

layout(push_constant, std430) uniform Params {
	mat4 clip_from_relative;
	vec3 origin;
	uint count;
	vec3 origin_low;
	float lod_threshold;
	uvec2 size;
	uint orthogonal;
	uint pad;
}
params;

bool hidden(vec3 center, vec3 half_extent) {
	vec2 lo = vec2(1.0);
	vec2 hi = vec2(-1.0);
	float nearest = 0.0;
	for (uint i = 0u; i < 8u; i++) {
		vec3 sign_vector = mix(vec3(-1.0), vec3(1.0), notEqual(uvec3(i) & uvec3(1, 2, 4), uvec3(0)));
		vec4 clip = params.clip_from_relative * vec4(center + half_extent * sign_vector, 1.0);
		// Crossing the eye, near plane or far plane requires clipping. Keep the object instead.
		if (clip.w <= 0.0 || clip.z <= 0.0 || clip.z >= clip.w) {
			return false;
		}
		vec3 ndc = clip.xyz / clip.w;
		lo = min(lo, ndc.xy);
		hi = max(hi, ndc.xy);
		nearest = max(nearest, ndc.z);
	}

	// Both bounds are inclusive. Round outwards and include one guard pixel on every side.
	vec2 size = vec2(params.size);
	uvec2 low = uvec2(clamp(floor((lo * 0.5 + 0.5) * size) - 1.0, vec2(0.0), size - 1.0));
	uvec2 high = uvec2(clamp(ceil((hi * 0.5 + 0.5) * size) + 1.0, vec2(0.0), size - 1.0));
	uvec2 dim = (params.size + 1u) >> 1u;
	low >>= 1u;
	high >>= 1u;
	uint base = 0u;
	while (any(greaterThan(high - low, uvec2(1u)))) {
		base += dim.x * dim.y;
		dim = (dim + 1u) >> 1u;
		low >>= 1u;
		high >>= 1u;
	}
	// At most four tiles cover the entire projected box. Equal depth is never rejected.
	uint row0 = base + low.y * dim.x;
	uint row1 = base + high.y * dim.x;
	float a = min(hierarchy.depths[row0 + low.x], hierarchy.depths[row0 + high.x]);
	float b = min(hierarchy.depths[row1 + low.x], hierarchy.depths[row1 + high.x]);
	return nearest + max(0.000002, nearest * 0.0001) < min(a, b);
}

void main() {
	uint index = gl_GlobalInvocationID.x;
	if (index >= params.count) {
		return;
	}
	uvec4 ref = candidates.data[index];
	ObjectData object = objects.data[ref.x];
	vec3 center = (object.center - params.origin) + (object.center_low.xyz - params.origin_low);
	if (params.size.x != 0u && hidden(center, object.half_extent)) {
		return;
	}

	// Each run already has one material, pipeline, mesh and surface. Classify its objects by LOD.
	float distance_to_box = params.orthogonal != 0u ? 1.0 : length(max(abs(center) - object.half_extent, vec3(0.0)));
	uint command = ref.y;
	for (uint level = 1u; level < ref.w; level++) {
		if (commands.data[ref.y + level].edge_length * object.scale > distance_to_box * params.lod_threshold) {
			break;
		}
		command = ref.y + level;
	}
	uint dst = atomicAdd(commands.data[command].instance_count, 1u);
	visible.ids[commands.data[command].visible_base + dst] = ref.z;
}
