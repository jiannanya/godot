#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 64) in;

layout(set = 0, binding = 0, std430) restrict readonly buffer Transforms {
	vec4 rows[];
}
transforms;

layout(set = 0, binding = 1, std430) restrict writeonly buffer Visible {
	uint ids[];
}
visible;

// Matches InstanceCulling::Command. The first five words form a draw-indirect command.
struct Command {
	uint element_count;
	uint instance_count;
	uint first;
	uint vertex_offset;
	uint first_instance;
	uint transform_offset;
	uint stride;
	uint visible_offset;
};

layout(set = 0, binding = 2, std430) restrict buffer Commands {
	Command data[];
}
commands;

layout(push_constant, std430) uniform Params {
	vec4 planes[6];
	vec3 center;
	uint count;
	vec3 half_extent;
	uint command;
}
params;

shared uint group_count;
shared uint group_base;

bool is_visible(uint id) {
	uint offset = (commands.data[params.command].transform_offset + id) * commands.data[params.command].stride;
	mat3x4 rows = mat3x4(transforms.rows[offset], transforms.rows[offset + 1], transforms.rows[offset + 2]);
	vec3 center = vec4(params.center, 1.0) * rows;
	// Transform each plane normal into mesh space. This also handles sheared and mirrored instances.
	for (int i = 0; i < 6; i++) {
		vec4 plane = params.planes[i];
		float radius = dot(abs((rows * plane.xyz).xyz), params.half_extent);
		float distance_to_plane = dot(plane.xyz, center) - plane.w;
		float tolerance = 1e-5 * (1.0 + abs(plane.w) + dot(abs(plane.xyz), abs(center)) + radius);
		if (distance_to_plane > radius + tolerance) {
			return false;
		}
	}
	return true;
}

void main() {
	uint id = gl_GlobalInvocationID.x;
	if (gl_LocalInvocationIndex == 0) {
		group_count = 0;
	}
	barrier();

	bool keep = id < params.count && is_visible(id);
	uint local_index = 0;
	if (keep) {
		local_index = atomicAdd(group_count, 1);
	}
	barrier();

	// One global reservation per non-empty workgroup, independent of subgroup width.
	if (gl_LocalInvocationIndex == 0 && group_count > 0) {
		group_base = atomicAdd(commands.data[params.command].instance_count, group_count);
	}
	barrier();

	if (keep) {
		visible.ids[commands.data[params.command].visible_offset + group_base + local_index] = id;
	}
}
