#define CUB_DISABLE_BF16_SUPPORT

// === required by GLM ===
#define GLM_FORCE_CUDA
#define CUDA_VERSION 12000
namespace std{
	using size_t = ::size_t;
};
// =======================

#include <curand_kernel.h>
#include <cooperative_groups.h>

#include "./libs/glm/glm/glm.hpp"
#include "./libs/glm/glm/gtc/matrix_transform.hpp"
#include "./libs/glm/glm/gtc/matrix_access.hpp"
#include "./libs/glm/glm/gtx/transform.hpp"
#include "./libs/glm/glm/gtc/quaternion.hpp"

#include "../utils.cuh"

#include "../HostDeviceInterface.h"


struct ClipVertex {
	vec4 clip;
	float depth;
	vec3 weights; // Barycentrics relative to the three original mesh vertices.
};

struct ScreenVertex {
	vec2 position;
	float reciprocalW;
	float depth;
	vec3 weights;
};

inline uint32_t packColor(vec4 color) {
	color = glm::clamp(color, vec4(0.0f), vec4(1.0f)) * 255.0f;
	return uint32_t(color.r) | (uint32_t(color.g) << 8) |
		(uint32_t(color.b) << 16) | (uint32_t(color.a) << 24);
}

inline vec4 unpackColor(uint32_t color) {
	return vec4(color & 255u, (color >> 8) & 255u,
		(color >> 16) & 255u, (color >> 24) & 255u) / 255.0f;
}

inline uint32_t triangleColor(const TriangleData& geometry, const TriangleMaterial& material,
	uint32_t first, vec3 weights) {
	vec4 tint(1.0f);
	if (geometry.colors && (material.mode == MATERIAL_MODE_VERTEXCOLOR || material.mode == MATERIAL_MODE_TEXTURED)) {
		tint = weights.x * unpackColor(geometry.colors[first]) +
			weights.y * unpackColor(geometry.colors[first + 1]) +
			weights.z * unpackColor(geometry.colors[first + 2]);
		if (material.mode == MATERIAL_MODE_VERTEXCOLOR) return packColor(vec4(vec3(tint), 1.0f));
	}
	if ((material.mode != MATERIAL_MODE_TEXTURED && material.mode != MATERIAL_MODE_UVS) || !geometry.uv)
		return packColor(material.color);

	vec2 uv = geometry.uv[first] * weights.x + geometry.uv[first + 1] * weights.y +
		geometry.uv[first + 2] * weights.z;
	uv = glm::clamp(uv / material.uv_scale + material.uv_offset, vec2(0.0f), vec2(1.0f));
	const Texture& texture = material.texture;
	if (material.mode == MATERIAL_MODE_UVS || texture.width <= 0 || texture.height <= 0)
		return packColor(vec4(uv, 0.0f, 1.0f));

	int x = min(int(uv.x * texture.width), texture.width - 1);
	int y = min(int(uv.y * texture.height), texture.height - 1);
	vec4 sampled = material.color;
	if (texture.data) {
		sampled = unpackColor(reinterpret_cast<const uint32_t*>(texture.data)[y * texture.width + x]);
	} else if (texture.surface != cudaSurfaceObject_t(-1)) {
		sampled = unpackColor(surf2Dread<uint32_t>(texture.surface, x * sizeof(uint32_t), y, cudaBoundaryModeClamp));
	} else if (texture.cutexture != cudaTextureObject_t(-1)) {
		float4 color = tex2D<float4>(texture.cutexture,
			fminf(uv.x * texture.width, float(texture.width - 1)),
			fminf(uv.y * texture.height, float(texture.height - 1)));
		sampled = vec4(color.x, color.y, color.z, color.w);
	}
	return packColor(sampled * tint);
}

inline float planeDistance(const ClipVertex& v, int plane) {
	switch (plane) {
	case 0: return v.depth - 0.00001f;
	case 1: return v.clip.w + v.clip.x;
	case 2: return v.clip.w - v.clip.x;
	case 3: return v.clip.w + v.clip.y;
	default: return v.clip.w - v.clip.y;
	}
}

// A triangle gains at most one vertex per clipping plane. Clip before the
// perspective divide to keep eye-crossing triangles numerically well behaved.
inline int clipToViewport(ClipVertex polygon[8]) {
	int count = 3;
	for (int plane = 0; plane < 5 && count >= 3; ++plane) {
		int outside = 0;
		for (int i = 0; i < count; ++i) outside += planeDistance(polygon[i], plane) < 0.0f;
		if (outside == 0) continue;
		if (outside == count) return 0;
		ClipVertex clipped[8];
		int nextCount = 0;
		ClipVertex prev = polygon[count - 1];
		float prevDistance = planeDistance(prev, plane);
		for (int i = 0; i < count; ++i) {
			ClipVertex curr = polygon[i];
			float distance = planeDistance(curr, plane);
			if ((prevDistance < 0 && distance > 0) || (prevDistance > 0 && distance < 0)) {
				float t = prevDistance / (prevDistance - distance);
				clipped[nextCount++] = {glm::mix(prev.clip, curr.clip, t), glm::mix(prev.depth, curr.depth, t),
					glm::mix(prev.weights, curr.weights, t)};
			}
			if (distance >= 0) clipped[nextCount++] = curr;
			prev = curr;
			prevDistance = distance;
		}
		count = nextCount;
		for (int i = 0; i < count; ++i) polygon[i] = clipped[i];
	}
	return count;
}
inline float edge(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }

inline void rasterizeFace(const ScreenVertex& a, const ScreenVertex& b, const ScreenVertex& c,
	const TriangleData& geometry, const TriangleMaterial& material, const RenderTarget& target,
	uint32_t first, int worker, int stride) {
	vec2 ab = b.position - a.position;
	vec2 ac = c.position - a.position;
	float area = edge(ab, ac);
	if (!isfinite(area) || area == 0.0f || (!material.doubleSided && area < 0.0f)) return;

	// Perspective barycentric numerators are linear in screen coordinates.
	// Their gradients give pixel distances to the three original edges, so
	// clipping a triangle does not introduce wireframe diagonals.
	vec3 edgeThreshold(0.f);
	if (material.wireframe) {
		vec3 v0 = a.weights * a.reciprocalW;
		vec3 dv1 = b.weights * b.reciprocalW - v0;
		vec3 dv2 = c.weights * c.reciprocalW - v0;
		vec3 dx = (ac.y * dv1 - ab.y * dv2) / area;
		vec3 dy = (ab.x * dv2 - ac.x * dv1) / area;
		vec3 squared = dx * dx + dy * dy;
		edgeThreshold = vec3(sqrtf(squared.x), sqrtf(squared.y), sqrtf(squared.z)) * material.wireWidth;
	}

	vec2 viewport(target.width, target.height);
	vec2 lower = glm::clamp(glm::min(a.position, glm::min(b.position, c.position)), vec2(0), viewport);
	vec2 upper = glm::clamp(glm::max(a.position, glm::max(b.position, c.position)), vec2(0), viewport);
	ivec2 begin(int(ceilf(lower.x)), int(ceilf(lower.y)));
	ivec2 end(min(int(floorf(upper.x)) + 1, target.width), min(int(floorf(upper.y)) + 1, target.height));
	int width = end.x - begin.x;
	int samples = width * (end.y - begin.y);
	for (int i = worker; i < samples; i += stride) {
		int x = begin.x + i % width;
		int y = begin.y + i / width;
		// Gaussian kernels sample at integer pixel coordinates.
		vec2 p = vec2(x, y) - a.position;
		float wb = edge(p, ac) / area;
		float wc = edge(ab, p) / area;
		float wa = 1.0f - wb - wc;
		if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;

		// Reciprocal W is constant for orthographic views. The same formula
		// therefore yields linear view depth there and perspective-correct Z otherwise.
		vec3 projected(wa * a.reciprocalW, wb * b.reciprocalW, wc * c.reciprocalW);
		if (material.wireframe) {
			vec3 edges = projected.x * a.weights + projected.y * b.weights + projected.z * c.weights;
			if (glm::all(glm::greaterThan(edges, edgeThreshold))) continue;
		}
		vec3 weights = projected / (projected.x + projected.y + projected.z);
		float depth = glm::dot(weights, vec3(a.depth, b.depth, c.depth));
		vec3 sourceWeights = weights.x * a.weights + weights.y * b.weights + weights.z * c.weights;
		uint32_t color = triangleColor(geometry, material, first, sourceWeights);
		uint64_t pixel = (uint64_t(__float_as_uint(depth)) << 32) | color;
		atomicMin(&target.framebuffer[x + y * target.width], pixel);
	}
}

extern "C" __global__
void kernel_drawTriangles(TriangleData geometry, TriangleMaterial material, RenderTarget target,
	uint32_t blocksPerTriangle) {
	uint32_t triangle = blockIdx.x / blocksPerTriangle;
	if (triangle >= geometry.count) return;
	uint32_t first = triangle * 3;
	__shared__ ScreenVertex vertices[8];
	__shared__ int vertexCount;
	if (threadIdx.x == 0) {
		mat4 modelView = target.view * geometry.transform;
		ClipVertex polygon[8];
		for (int i = 0; i < 3; ++i) {
			vec4 view = modelView * vec4(geometry.position[first + i], 1.0f);
			polygon[i] = {target.proj * view, -view.z, vec3(0.0f)};
			polygon[i].weights[i] = 1.0f;
		}
		vertexCount = clipToViewport(polygon);
		for (int i = 0; i < vertexCount; ++i) {
			const ClipVertex& v = polygon[i];
			float reciprocalW = 1.0f / v.clip.w;
			vertices[i] = {(vec2(v.clip) * reciprocalW * 0.5f + 0.5f) * vec2(target.width, target.height),
				reciprocalW, v.depth, v.weights};
		}
	}
	__syncthreads();
	int worker = (blockIdx.x % blocksPerTriangle) * blockDim.x + threadIdx.x;
	int stride = blocksPerTriangle * blockDim.x;
	for (int i = 1; i + 1 < vertexCount; ++i)
		rasterizeFace(vertices[0], vertices[i], vertices[i + 1], geometry, material,
			target, first, worker, stride);
}

extern "C" __global__
void kernel_compute_boundingbox(CommonLaunchArgs args, TriangleData model, vec3& min, vec3& max) {
	uint32_t triangle = cg::this_grid().thread_rank();
	if (triangle >= model.count) return;
	for (int i = 0; i < 3; ++i) {
		vec3 pos = vec3(model.transform * vec4(model.position[triangle * 3 + i], 1.0f));
		atomicMinFloat(&min.x, pos.x);
		atomicMinFloat(&min.y, pos.y);
		atomicMinFloat(&min.z, pos.z);
		atomicMaxFloat(&max.x, pos.x);
		atomicMaxFloat(&max.y, pos.y);
		atomicMaxFloat(&max.z, pos.z);
	}
}
