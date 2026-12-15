// Standalone CPU experiment. Build instructions and data limits are in README.md.
#include "meshoptimizer.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

using Clock = std::chrono::steady_clock;
constexpr unsigned MAX_VERTICES = 64;
constexpr unsigned MAX_TRIANGLES = 124;

static void check(bool condition) {
	if (!condition) {
		std::fprintf(stderr, "Invalid grid or meshlet output.\n");
		std::exit(1);
	}
}

static unsigned parse_dimension(const char *arg) {
	unsigned n = 0;
	const char *end = arg + std::strlen(arg);
	const auto result = std::from_chars(arg, end, n);
	check(result.ec == std::errc() && result.ptr == end && n > 0 && n <= 4096);
	return n;
}

struct Stats {
	size_t meshlets = 0;
	size_t references = 0;
	size_t triangles = 0;
	double build_ms = 0;
};

static void build_tile(Stats &stats, unsigned x0, unsigned y0, unsigned n) {
	const unsigned stride = n + 1;
	const size_t vertices = size_t(stride) * stride;
	std::vector<float> positions(vertices * 3);
	std::vector<unsigned> indices(size_t(n) * n * 6);
	for (unsigned y = 0; y <= n; ++y) {
		for (unsigned x = 0; x <= n; ++x) {
			const unsigned i = y * stride + x;
			// Derive heights from global coordinates so tile boundaries agree.
			const unsigned gx = x + x0, gy = y + y0;
			positions[3 * i] = float(gx);
			positions[3 * i + 1] = float((gx * 13u ^ gy * 17u) & 255u) / 512.0f;
			positions[3 * i + 2] = float(gy);
			if (x < n && y < n) {
				unsigned *p = indices.data() + 6 * (y * n + x);
				p[0] = i;
				p[1] = i + stride;
				p[2] = i + 1;
				p[3] = i + 1;
				p[4] = i + stride;
				p[5] = i + stride + 1;
			}
		}
	}
	std::vector<meshopt_Meshlet> clusters(meshopt_buildMeshletsBound(indices.size(), MAX_VERTICES, MAX_TRIANGLES));
	std::vector<unsigned> refs(indices.size());
	std::vector<unsigned char> micro(indices.size());
	const auto start = Clock::now();
	const size_t count = meshopt_buildMeshlets(clusters.data(), refs.data(), micro.data(), indices.data(), indices.size(),
			positions.data(), vertices, 3 * sizeof(float), MAX_VERTICES, MAX_TRIANGLES, 0.0f);
	stats.build_ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
	check(count > 0 && count <= clusters.size());
	stats.meshlets += count;

	// Recover each ordered input triangle exactly once, independently of cluster order.
	std::vector<bool> seen(indices.size() / 3);
	for (size_t i = 0; i < count; ++i) {
		const auto &m = clusters[i];
		check(m.vertex_count <= MAX_VERTICES && m.triangle_count <= MAX_TRIANGLES);
		check(size_t(m.vertex_offset) + m.vertex_count <= refs.size());
		check(size_t(m.triangle_offset) + 3 * m.triangle_count <= micro.size());
		stats.references += m.vertex_count;
		stats.triangles += m.triangle_count;
		for (unsigned t = 0; t < m.triangle_count; ++t) {
			unsigned v[3];
			for (unsigned k = 0; k < 3; ++k) {
				unsigned j = micro[m.triangle_offset + 3 * t + k];
				check(j < m.vertex_count);
				v[k] = refs[m.vertex_offset + j];
				check(v[k] < vertices);
			}
			const bool second = v[2] != v[0] + 1;
			check(!second || v[0] > 0);
			const unsigned origin = v[0] - unsigned(second);
			check(origin / stride < n && origin % stride < n);
			const size_t face = 2 * ((origin / stride) * n + origin % stride) + unsigned(second);
			check(!seen[face] && std::equal(v, v + 3, indices.data() + 3 * face));
			seen[face] = true;
		}
	}
	check(std::find(seen.begin(), seen.end(), false) == seen.end());
}

int main(int argc, char **argv) {
	if (argc != 3) {
		std::fprintf(stderr, "Usage: meshlet_bench grid_side tile_side (1..4096, tile divides grid)\n");
		return 2;
	}
	const unsigned grid = parse_dimension(argv[1]), tile = parse_dimension(argv[2]);
	check(grid % tile == 0);
	Stats stats;
	const auto start = Clock::now();
	for (unsigned y = 0; y < grid; y += tile) {
		for (unsigned x = 0; x < grid; x += tile) {
			build_tile(stats, x, y, tile);
		}
	}
	const double total_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
	check(stats.triangles == 2ull * grid * grid);
	double peak_mib = -1.0;
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS memory = {};
	check(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)) != 0);
	peak_mib = double(memory.PeakWorkingSetSize) / 1048576.0;
#endif
	std::printf("%u,%u,%zu,%zu,%zu,%.3f,%.3f,%.2f\n", grid, tile, stats.triangles, stats.meshlets, stats.references, stats.build_ms, total_ms, peak_mib);
}
