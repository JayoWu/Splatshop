#pragma once

// based on https://github.com/sjtuzq/point-radiance/blob/main/modules/sh.py (Differentiable Point-Based Radiance Fields for Efficient View Synthesis)
// and Inria 3DGS forward.cu - computeColorFromSH() (3D Gaussian Splatting for Real-Time Radiance Field Rendering)
inline vec3 getHarmonics(
	int degree,
	vec3 camdir,
	const vec3* sh
){
	// SH coefficients from https://github.com/sjtuzq/point-radiance/blob/main/modules/sh.py
	// (BSD 2-clause license), Copyright 2021 The PlenOctree Authors.
	// constexpr float C0 = 0.28209479177387814;
	constexpr float C1 = 0.4886025119029199;
	constexpr float C2[] = {
		 1.0925484305920792f,
		-1.0925484305920792f,
		 0.31539156525252005f,
		-1.0925484305920792f,
		 0.5462742152960396f
	};
	constexpr float C3[] = {
		-0.5900435899266435f,
		 2.890611442640554f,
		-0.4570457994644658f,
		 0.3731763325901154f,
		-0.4570457994644658f,
		 1.445305721320277f,
		-0.5900435899266435f
	};

	float xx = camdir.x * camdir.x;
	float yy = camdir.y * camdir.y;
	float zz = camdir.z * camdir.z;
	float xy = camdir.x * camdir.y;
	float yz = camdir.y * camdir.z;
	float xz = camdir.x * camdir.z;

	vec3 result = {0.0f, 0.0f, 0.0f};

	if(degree > 0){
		result = result -
			C1 * camdir.y * sh[0] +
			C1 * camdir.z * sh[1] -
			C1 * camdir.x * sh[2];
	}

	if(degree > 1){
		result = result +
			C2[0] * xy * sh[3] +
			C2[1] * yz * sh[4] +
			C2[2] * (2.0f * zz - xx - yy) * sh[5] +
			C2[3] * xz * sh[6] +
			C2[4] * (xx - yy) * sh[7];
	}

	if(degree > 2){
		result = result +
			C3[0] * camdir.y * (3.0f * xx - yy) * sh[8] +
			C3[1] * xy * camdir.z * sh[9] +
			C3[2] * camdir.y * (4.0f * zz - xx - yy) * sh[10] +
			C3[3] * camdir.z * (2.0f * zz - 3.0f * xx - 3.0f * yy) * sh[11] +
			C3[4] * camdir.x * (4.0f * zz - xx - yy) * sh[12] +
			C3[5] * camdir.z * (xx - yy) * sh[13] +
			C3[6] * camdir.x * (xx - 3.0f * yy) * sh[14];
	}

	return result;
}

inline vec4 sampleTsogColor(const GaussianData& model, unsigned int index, vec3 dir, float shWeight) {
	// Decode DC in float space and add directional SH before clamping the
	// sum. Signed DC can contribute a negative value or one greater than 1.
	vec3 rgb = vec3(0.5f) + 0.28209479177387814f * model.tsogDC[index];
	if (model.shDegree > 0 && shWeight > 0.0f) {
		unsigned int coefficients = (model.shDegree + 1) * (model.shDegree + 1) - 1;
		const vec3* sh = model.tsogShPalette + coefficients * model.tsogShLabels[index];
		rgb += shWeight * getHarmonics(model.shDegree, dir, sh);
	}
	return vec4(glm::max(rgb, vec3(0.0f)), model.tsogOpacity[index]);
}

inline vec4 sampleSplatColor(const GaussianData& model, unsigned int index, const mat4& modelView) {
	if (!model.tsogDC) return model.color[index].normalized();

	vec3 dir(0.0f);
	if (model.shDegree > 0) {
		vec3 camera = vec3(glm::inverse(modelView)[3]);
		vec3 delta = model.position[index] - camera;
		float norm2 = glm::dot(delta, delta);
		dir = norm2 > 0.0f ? delta * rsqrtf(norm2) : vec3(0.0f);
	}
	return sampleTsogColor(model, index, dir, 1.0f);
}

// The upper flag byte is a staging-only shared RGB exponent. Static layers
// and SDR samples keep the original RGBA8 representation (exponent zero).
inline uint32_t packStagedColor(vec4 color, bool allowHdr, uint32_t& flags) {
	float peak = glm::max(color.r, glm::max(color.g, color.b));
	if (allowHdr && peak > 1.0f) {
		int exponent;
		float fraction = frexpf(peak, &exponent);
		if (fraction == 0.5f) --exponent;
		color.r = ldexpf(color.r, -exponent);
		color.g = ldexpf(color.g, -exponent);
		color.b = ldexpf(color.b, -exponent);
		flags |= uint32_t(exponent) << 24;
	}
	return to32BitColor(color);
}

inline vec4 unpackStagedColor(uint32_t color, uint32_t flags, float rgbUnit) {
	int exponent = int(flags >> 24);
	vec3 rgb(float(color & 255u), float((color >> 8) & 255u), float((color >> 16) & 255u));
	rgb *= rgbUnit;
	if (exponent != 0) rgb = vec3(ldexpf(rgb.r, exponent), ldexpf(rgb.g, exponent), ldexpf(rgb.b, exponent));
	return vec4(rgb, float(color >> 24) / 255.0f);
}
