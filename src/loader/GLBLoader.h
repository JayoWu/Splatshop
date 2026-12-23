#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

struct GLB {
	std::string name;
	std::vector<glm::vec3> positions;
	std::vector<glm::vec2> uvs;
	std::vector<uint32_t> colors;
	glm::vec4 baseColor{1.0f};
	bool doubleSided = false;
	glm::ivec2 textureSize{};
	std::vector<uint8_t> texture;
};

struct GLBLoader {
	static GLB load(const std::filesystem::path& path);
	static void load(const std::filesystem::path& path, const std::function<void(GLB)>& onMeshParsed,
	                 const std::filesystem::path& allowedRoot = {});
};
