#include "SceneImport.h"

#include "SplatEditor.h"
#include "hybrid_scene/GeometryIO.h"
#include "tsog/TsogSceneNode.h"

#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
std::shared_ptr<SNPoints> makePointCloud(const std::string& name, const hybrid_scene::Geometry& geometry) {
	static_assert(sizeof(glm::vec3) == 3 * sizeof(float));
	if (geometry.positions.size() > std::numeric_limits<int>::max()) {
		throw std::runtime_error("Point count exceeds the renderer limit");
	}

	auto points = std::make_shared<Points>();
	points->name = name;
	points->numPoints = geometry.positions.size();
	points->numPointsLoaded = static_cast<int>(points->numPoints);
	points->position = std::make_shared<Buffer>(geometry.positions.size() * sizeof(glm::vec3));
	points->color = std::make_shared<Buffer>(geometry.colors.size() * sizeof(uint32_t));
	std::memcpy(points->position->data, geometry.positions.data(), points->position->size);
	std::memcpy(points->color->data, geometry.colors.data(), points->color->size);
	for (const auto& position : geometry.positions) {
		points->min = glm::min(points->min, position);
		points->max = glm::max(points->max, position);
	}
	return std::make_shared<SNPoints>(name, points);
}
}

void importSceneAsset(SplatEditor& editor, const std::filesystem::path& path) {
	if (!std::filesystem::exists(path)) throw std::runtime_error("File does not exist");

	const auto extension = path.extension().string();
	if (std::filesystem::is_directory(path) || iEndsWith(extension, ".json")) {
		auto file = std::filesystem::is_directory(path) ? path / "scene.json" : path;
		openSceneProject(editor, file, false);
		return;
	}

	auto nodes = readSceneLayers(path);
	editor.scene.world->children.insert(editor.scene.world->children.end(), nodes.begin(), nodes.end());
	editor.setSelectedNode(nodes.front().get());
}

std::vector<std::shared_ptr<SceneNode>> readSceneLayers(const std::filesystem::path& path,
                                                       const std::filesystem::path& gltfRoot) {
	const auto extension = path.extension().string();
	const auto utf8Name = path.filename().u8string();
	const std::string name(utf8Name.begin(), utf8Name.end());
	std::vector<std::shared_ptr<SceneNode>> nodes;
	if (iEndsWith(extension, ".tsog")) {
		auto source = tsog::decode(path);
		auto layer = std::make_shared<TsogSceneNode>(name, source);
		println("Loaded TSOG {} ({} Gaussians, {} display frames, {:.3f}s)", name, source.positions.size(), source.frames, source.duration);
		if (!source.audioMime.empty()) println("TSOG audio is present; playing visuals without sound ({})", source.audioMime);
		nodes.push_back(std::move(layer));
	} else if (iEndsWith(extension, ".ply")) {
		if (hybrid_scene::classifyPly(path) == hybrid_scene::PlyKind::Gaussian) {
			auto splats = GSPlyLoader::load(path);
			nodes.push_back(std::make_shared<SNSplats>(name, splats));
		} else {
			nodes.push_back(makePointCloud(name, hybrid_scene::loadPointPly(path)));
		}
	} else if (iEndsWith(extension, ".obj")) {
		auto geometry = hybrid_scene::loadObjMesh(path);
		auto mesh = std::make_shared<SNTriangles>(name);
		mesh->set(geometry.positions, {}, geometry.colors);
		mesh->material.mode = MATERIAL_MODE_VERTEXCOLOR;
		mesh->material.doubleSided = true;
		nodes.push_back(mesh);
	} else if (iEndsWith(extension, ".glb") || iEndsWith(extension, ".gltf")) {
		GLBLoader::load(path, [&](const GLB& glb) {
			auto mesh = std::make_shared<SNTriangles>(glb.name.empty() ? name : name + " / " + glb.name);
			mesh->set(glb.positions, glb.uvs, glb.colors);
			mesh->material.color = glb.baseColor;
			mesh->material.doubleSided = glb.doubleSided;
			if (!glb.colors.empty()) mesh->material.mode = MATERIAL_MODE_VERTEXCOLOR;
			if (!glb.texture.empty()) mesh->setTexture(glb.textureSize, glb.texture.data());
			nodes.push_back(mesh);
		}, gltfRoot);
	} else {
		throw std::runtime_error("Unsupported asset format");
	}
	if (nodes.empty()) throw std::runtime_error("No renderable geometry in this file");
	for (auto& node : nodes) node->sourceFile = std::filesystem::canonical(path);
	return nodes;
}
