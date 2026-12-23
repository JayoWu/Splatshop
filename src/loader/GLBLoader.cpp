#include "GLBLoader.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf/cgltf.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {
constexpr auto maxElements = std::numeric_limits<int>::max();

// cgltf passes UTF-8 paths for both the document and its external buffers.
cgltf_result readFile(const cgltf_memory_options*, const cgltf_file_options* options, const char* path,
                      cgltf_size* size, void** data) {
	namespace fs = std::filesystem;
	fs::path input;
	try {
		input = fs::u8path(path);
		if (options && options->user_data) {
			// cgltf has already decoded URI escapes. Check the actual path at
			// every open, including external buffers, textures and symlinks.
			const auto& root = *static_cast<const fs::path*>(options->user_data);
			input = fs::canonical(input);
			auto relative = input.lexically_relative(root);
			if (relative.empty() || *relative.begin() == ".." || !fs::is_regular_file(input))
				return cgltf_result_file_not_found;
		}
	} catch (const std::exception&) { return cgltf_result_io_error; }
	std::ifstream file(input, std::ios::binary | std::ios::ate);
	if (!file) return cgltf_result_file_not_found;
	auto length = static_cast<std::streamoff>(file.tellg());
	if (length <= 0 || *size > static_cast<size_t>(length)) return cgltf_result_data_too_short;
	if (!*size) *size = static_cast<size_t>(length);
	auto bytes = std::unique_ptr<void, decltype(&std::free)>(std::malloc(*size), &std::free);
	if (!bytes) return cgltf_result_out_of_memory;
	file.seekg(0);
	if (!file.read(static_cast<char*>(bytes.get()), *size)) return cgltf_result_io_error;
	*data = bytes.release();
	return cgltf_result_success;
}

void require(bool valid, const char* message) {
	if (!valid) throw std::runtime_error(message);
}

void decodeImage(GLB& mesh, const uint8_t* bytes, size_t size) {
	require(bytes && size && size <= maxElements, "Invalid glTF texture size");
	int width, height, channels;
	auto pixels = std::unique_ptr<stbi_uc, decltype(&stbi_image_free)>(
		stbi_load_from_memory(bytes, int(size), &width, &height, &channels, 4), &stbi_image_free);
	require(bool(pixels), "Could not decode glTF base-color texture");
	mesh.textureSize = {width, height};
	mesh.texture.assign(pixels.get(), pixels.get() + size_t(width) * height * 4);
}

void checkLocalUri(const char* value) {
	if (!value || std::string_view(value).starts_with("data:")) return;
	std::string uri(value);
	uri.resize(cgltf_decode_uri(uri.data()));
	require(!uri.empty() && uri.find('\0') == std::string::npos && uri.find(':') == std::string::npos &&
	        uri.front() != '/' && uri.front() != '\\' && !std::filesystem::u8path(uri).has_root_path(),
	        "Expected a relative glTF resource path");
}

void loadImage(GLB& mesh, const cgltf_image& image, const std::filesystem::path& folder,
               const cgltf_file_options& files) {
	if (image.buffer_view) {
		decodeImage(mesh, cgltf_buffer_view_data(image.buffer_view), image.buffer_view->size);
		return;
	}
	require(image.uri, "Missing glTF base-color image");
	std::string uri(image.uri);
	void* raw = nullptr;
	size_t size = 0;
	if (uri.starts_with("data:")) {
		const auto separator = uri.find(";base64,");
		require(separator != std::string::npos, "Unsupported glTF image data URI");
		std::string_view payload(uri.data() + separator + 8);
		require(payload.size() >= 4 && payload.size() % 4 == 0, "Invalid base64 texture");
		size = payload.size() / 4 * 3 - payload.ends_with("=") - payload.ends_with("==");
		cgltf_options options{};
		require(cgltf_load_buffer_base64(&options, size, payload.data(), &raw) == cgltf_result_success,
		        "Invalid glTF image data URI");
	} else {
		require(uri.find("://") == std::string::npos, "External glTF texture must be a local file");
		uri.resize(cgltf_decode_uri(uri.data()));
		auto path = (folder / std::filesystem::u8path(uri)).u8string();
		require(readFile(nullptr, &files, reinterpret_cast<const char*>(path.c_str()), &size, &raw) == cgltf_result_success,
		        "Could not read glTF texture file");
	}
	std::unique_ptr<void, decltype(&std::free)> storage(raw, &std::free);
	decodeImage(mesh, static_cast<const uint8_t*>(raw), size);
}

glm::vec4 attribute(const cgltf_accessor& accessor, size_t index, size_t components) {
	glm::vec4 value(1.0f);
	require(cgltf_accessor_read_float(&accessor, index, &value[0], components), "Unsupported glTF accessor");
	for (size_t c = 0; c < components; ++c) {
		require(std::isfinite(value[c]), "Non-finite glTF vertex attribute");
	}
	return value;
}

uint32_t colorBytes(glm::vec4 value) {
	auto c = glm::uvec4(glm::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
	return c.x | (c.y << 8) | (c.z << 16) | (c.w << 24);
}

GLB decodePrimitive(const cgltf_primitive& primitive, const glm::mat4& world, const std::filesystem::path& folder,
                    const cgltf_file_options& files) {
	require(!primitive.has_draco_mesh_compression, "Draco-compressed meshes are unsupported");
	const auto* positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
	require(positions && positions->type == cgltf_type_vec3, "glTF triangle mesh needs VEC3 positions");

	GLB mesh;
	const cgltf_texture_view* texture = nullptr;
	if (const auto* material = primitive.material) {
		mesh.doubleSided = material->double_sided;
		if (material->has_pbr_metallic_roughness) {
			const auto& pbr = material->pbr_metallic_roughness;
			std::copy_n(pbr.base_color_factor, 4, &mesh.baseColor[0]);
			if (pbr.base_color_texture.texture) texture = &pbr.base_color_texture;
		}
	}
	const auto* colors = cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0);
	require(!colors || colors->type == cgltf_type_vec3 || colors->type == cgltf_type_vec4,
	        "glTF vertex colors must be VEC3 or VEC4");
	// Keep UVs for the editor's UV display even without a base-color texture.
	const cgltf_accessor* uvs = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
	require(!uvs || uvs->type == cgltf_type_vec2, "Invalid glTF texture coordinates");
	if (texture) {
		auto uvSet = texture->has_transform && texture->transform.has_texcoord ? texture->transform.texcoord : texture->texcoord;
		uvs = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, uvSet);
		require(uvs && uvs->type == cgltf_type_vec2, "Missing glTF base-color texture coordinates");
		require(texture->texture->image, "Unsupported glTF base-color texture encoding");
		loadImage(mesh, *texture->texture->image, folder, files);
	}
	auto indices = primitive.indices;
	require(!indices || !indices->is_sparse, "Sparse glTF index accessors are unsupported");
	const auto count = indices ? indices->count : positions->count;
	require(count <= maxElements && count % 3 == 0 && count > 0, "Invalid glTF triangle count");
	mesh.positions.reserve(count);
	if (uvs) mesh.uvs.reserve(count);
	const bool vertexColors = colors || (texture && mesh.baseColor != glm::vec4(1.0f));
	if (vertexColors) mesh.colors.reserve(count);
	const bool mirrored = glm::determinant(glm::mat3(world)) < 0.0f;

	for (size_t i = 0; i < count; ++i) {
		const size_t corner = i % 3;
		const size_t offset = mirrored && corner != 0 ? i - corner + (3 - corner) : i;
		const size_t index = indices ? cgltf_accessor_read_index(indices, offset) : offset;
		require(index < positions->count, "glTF triangle index exceeds vertex count");
		auto position = world * attribute(*positions, index, 3);
		require(std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z),
		        "Invalid glTF node transform");
		mesh.positions.emplace_back(position);
		if (vertexColors) {
			auto color = colors ? attribute(*colors, index, cgltf_num_components(colors->type)) : glm::vec4(1.0f);
			mesh.colors.push_back(colorBytes(mesh.baseColor * color));
		}
		if (uvs) {
			glm::vec2 uv = attribute(*uvs, index, 2);
			if (texture && texture->has_transform) {
				const auto& t = texture->transform;
				uv *= glm::vec2(t.scale[0], t.scale[1]);
				float c = std::cos(t.rotation), s = std::sin(t.rotation);
				uv = glm::vec2(c*uv.x - s*uv.y + t.offset[0], s*uv.x + c*uv.y + t.offset[1]);
			}
			mesh.uvs.push_back(uv);
		}
	}
	return mesh;
}
}

void GLBLoader::load(const std::filesystem::path& path, const std::function<void(GLB)>& onMeshParsed,
                     const std::filesystem::path& allowedRoot) {
	cgltf_options options{};
	options.file.read = readFile;
	std::filesystem::path root;
	if (!allowedRoot.empty()) {
		root = std::filesystem::canonical(allowedRoot);
		options.file.user_data = &root;
	}
	auto utf8 = path.u8string();
	auto filename = reinterpret_cast<const char*>(utf8.c_str());
	cgltf_data* parsed = nullptr;
	require(cgltf_parse_file(&options, filename, &parsed) == cgltf_result_success, "Invalid glTF document");
	std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(parsed, &cgltf_free);
	if (options.file.user_data) {
		for (const auto& buffer : std::span(parsed->buffers, parsed->buffers_count)) checkLocalUri(buffer.uri);
		for (const auto& image : std::span(parsed->images, parsed->images_count)) checkLocalUri(image.uri);
	}
	// Check buffer ranges before validating the loaded index streams.
	require(cgltf_validate(parsed) == cgltf_result_success, "Invalid glTF geometry layout");
	require(cgltf_load_buffers(&options, parsed, filename) == cgltf_result_success, "Could not read glTF buffers");
	require(cgltf_validate(parsed) == cgltf_result_success, "Invalid glTF buffer contents");
	for (const auto& view : std::span(parsed->buffer_views, parsed->buffer_views_count)) {
		require(!view.has_meshopt_compression, "Meshopt-compressed meshes are unsupported");
	}

	size_t emitted = 0;
	auto emit = [&](const cgltf_mesh& source, const glm::mat4& world, const char* name) {
		for (const auto& primitive : std::span(source.primitives, source.primitives_count)) {
			if (primitive.type != cgltf_primitive_type_triangles) continue;
			auto mesh = decodePrimitive(primitive, world, path.parent_path(), options.file);
			if (name) mesh.name = name;
			onMeshParsed(std::move(mesh));
			++emitted;
		}
	};

	std::vector<cgltf_node*> nodes;
	auto* scene = parsed->scene ? parsed->scene : (parsed->scenes_count ? parsed->scenes : nullptr);
	if (scene && scene->nodes_count) {
		nodes.assign(scene->nodes, scene->nodes + scene->nodes_count);
	} else if (!scene) {
		for (auto& node : std::span(parsed->nodes, parsed->nodes_count)) {
			if (!node.parent) nodes.push_back(&node);
		}
		if (!parsed->nodes_count) {
			for (auto& mesh : std::span(parsed->meshes, parsed->meshes_count)) emit(mesh, glm::mat4(1.0f), mesh.name);
		}
	}
	while (!nodes.empty()) {
		auto* node = nodes.back();
		nodes.pop_back();
		if (node->mesh) {
			glm::mat4 world;
			cgltf_node_transform_world(node, &world[0][0]);
			emit(*node->mesh, world, node->name ? node->name : node->mesh->name);
		}
		if (node->children_count) nodes.insert(nodes.end(), node->children, node->children + node->children_count);
	}
	require(emitted > 0, "No triangle primitives in the active glTF scene");
}

GLB GLBLoader::load(const std::filesystem::path& path) {
	GLB first;
	load(path, [&](GLB mesh) {
		if (first.positions.empty()) first = std::move(mesh);
	});
	return first;
}
