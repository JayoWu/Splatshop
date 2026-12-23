#include "loader/GLBLoader.h"
#include <json/json.hpp>
#include <array>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using nlohmann::json;
namespace fs = std::filesystem;

namespace {
void check(bool ok, const char* message) {
	if (!ok) throw std::runtime_error(message);
}

void write(const fs::path& path, const std::string& data) {
	std::ofstream out(path, std::ios::binary);
	out.exceptions(std::ios::failbit | std::ios::badbit);
	out.write(data.data(), data.size());
}

template<class T> void append(std::string& out, T value) {
	auto bytes = std::bit_cast<std::array<char, sizeof(T)>>(value);
	if constexpr (std::endian::native == std::endian::little) out.append(bytes.begin(), bytes.end());
	else out.append(bytes.rbegin(), bytes.rend());
}

void saveGlb(const fs::path& file, const json& js, std::string bin) {
	auto text = js.dump();
	while (text.size() % 4) text += ' ';
	while (bin.size() % 4) bin += '\0';
	std::string output;
	for (uint32_t v : {0x46546c67u, 2u, uint32_t(28 + text.size() + bin.size()), uint32_t(text.size()), 0x4e4f534au})
		append(output, v);
	output += text;
	append(output, uint32_t(bin.size()));
	append(output, 0x004e4942u);
	write(file, output + bin);
}

void run(const fs::path& dir) {
	std::string bin;
	for (glm::vec3 v : {glm::vec3(0), glm::vec3(1,0,0), glm::vec3(0,1,0)}) {
		append(bin, uint32_t(77));
		append(bin, v.x); append(bin, v.y); append(bin, v.z);
	}
	for (uint16_t index : {2, 0, 1}) append(bin, index);
	json js = json::parse(R"({
		"asset":{"version":"2.0"},"buffers":[{"byteLength":54}],
		"bufferViews":[{"buffer":0,"byteOffset":48,"byteLength":6},{"buffer":0,"byteLength":48,"byteStride":16}],
		"accessors":[{"bufferView":1,"byteOffset":4,"componentType":5126,"count":3,"type":"VEC3"},
		             {"bufferView":0,"componentType":5123,"count":3,"type":"SCALAR"}],
		"meshes":[{"primitives":[{"indices":1,"attributes":{"POSITION":0}}]}],
		"nodes":[{"translation":[3,0,0],"children":[1]},{"translation":[0,4,0],"name":"model","mesh":0},
		         {"translation":[100,0,0],"mesh":0}],
		"scenes":[{"nodes":[0]},{"nodes":[2]}],"scene":0})");
	auto file = dir / "triangle.glb";
	saveGlb(file, js, bin);
	size_t models = 0;
	GLBLoader::load(file, [&](GLB model) {
		++models;
		check(model.name == "model" && model.positions == std::vector<glm::vec3>{{3,5,0},{3,4,0},{4,4,0}},
		      "GLB 16-bit indices, strides, or parent transforms were lost");
		check(model.texture.empty() && model.baseColor == glm::vec4(1), "Texture-free default material");
	});
	check(models == 1, "An inactive glTF scene was imported");

	// Exercise an unindexed .gltf with relative buffers and a texture as well.
	bin.resize(48);
	for (float uv : {0.f,0.f, 1.f,0.f, 0.f,1.f}) append(bin, uv);
	js["buffers"][0] = {{"byteLength",bin.size()},{"uri","positions.bin"}};
	js["bufferViews"][0] = {{"buffer",0},{"byteOffset",48},{"byteLength",24}};
	js["accessors"][1] = {{"bufferView",0},{"componentType",5126},{"count",3},{"type","VEC2"}};
	auto& primitive = js["meshes"][0]["primitives"][0];
	primitive.erase("indices");
	primitive["attributes"]["TEXCOORD_0"] = 1;
	primitive["material"] = 0;
	js["images"] = {{{"uri","red%20pixel.ppm"}}};
	js["textures"] = {{{"source",0}}};
	js["materials"] = {{{"doubleSided",true},{"pbrMetallicRoughness",{{"baseColorTexture",{{"index",0}}},{"baseColorFactor",{0.5,1,1,1}}}}}};
	write(dir / "positions.bin", bin);
	write(dir / "red pixel.ppm", std::string("P6\n1 1\n255\n") + std::string("\xff\0\0",3));
	write(dir / "triangle.gltf", js.dump());
	auto model = GLBLoader::load(dir / "triangle.gltf");
	check(model.positions[0] == glm::vec3(3,4,0) && model.uvs[2] == glm::vec2(0,1), "Unindexed glTF");
	check(model.doubleSided && model.colors.front() == 0xffffff80u && model.texture == std::vector<uint8_t>{255,0,0,255},
	      "glTF texture or tint was lost");
	auto uvOnly = js;
	uvOnly["meshes"][0]["primitives"][0].erase("material");
	write(dir / "uv.gltf", uvOnly.dump());
	auto untextured = GLBLoader::load(dir / "uv.gltf");
	check(untextured.uvs == model.uvs && untextured.texture.empty(), "Untextured mesh lost its UVs");
	// The restricted importer accepts relative textures and buffers but rejects
	// decoded references that leave the chosen asset tree.
	auto restricted = dir / "assets";
	fs::create_directory(restricted);
	write(restricted / "positions.bin", bin);
	fs::copy_file(dir / "red pixel.ppm", restricted / "red pixel.ppm");
	auto loadRestricted = [&](const json& doc) {
		write(restricted / "mesh.gltf", doc.dump());
		size_t emitted = 0;
		try { GLBLoader::load(restricted / "mesh.gltf", [&](GLB) { ++emitted; }, restricted); }
		catch (const std::runtime_error&) { return false; }
		return emitted == 1;
	};
	check(loadRestricted(js), "In-root dependencies must load");
	auto bad = js;
	bad["buffers"][0]["uri"] = "%2e%2e/positions.bin";
	check(!loadRestricted(bad), "Out-of-root buffer accepted");
	bad = js;
	bad["images"][0]["uri"] = "../red%20pixel.ppm";
	check(!loadRestricted(bad), "Out-of-root texture accepted");
	bad["images"][0]["uri"] = (dir / "red pixel.ppm").string();
	check(!loadRestricted(bad), "Absolute texture accepted");
	js["accessors"][0]["byteOffset"] = 60;
	write(dir / "bad.gltf", js.dump());
	bool rejected = false;
	try { GLBLoader::load(dir / "bad.gltf"); } catch (const std::runtime_error&) { rejected = true; }
	check(rejected, "Out-of-range glTF buffer accepted");
}
}

int main() {
	auto dir = fs::temp_directory_path() / ("splatshop-gltf-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::create_directory(dir);
	try {
		run(dir);
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		fs::remove_all(dir);
		return 1;
	}
	fs::remove_all(dir);
}
