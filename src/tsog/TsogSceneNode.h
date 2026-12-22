#pragma once

#include "scene/SNSplats.h"
#include "scene/Scene.h"
#include "tsog/Playback.h"
#include "tsog/TsogClip.h"

#include <memory>

// The source clip owns immutable, index-correlated data. It exposes a Gaussian
// view for rendering, separate from the editable SNSplats nodes in the tree.
class TsogSceneNode final : public SceneNode {
public:
	TsogSceneNode(std::string name, const tsog::Clip& source);
	~TsogSceneNode();
	TsogSceneNode(const TsogSceneNode&) = delete;
	TsogSceneNode& operator=(const TsogSceneNode&) = delete;

	void update(double elapsed);
	SNSplats& renderView();
	std::uint64_t getGpuMemoryUsage() override;
	Box3 getBoundingBox() override { return worldBounds(aabb); }

	tsog::Playback playback;
	const tsog::Timeline timeline;
	const double fps;
	const std::string audioMime;

private:
	void sample();
	struct Storage;
	std::unique_ptr<Storage> storage;
};

// Geometry edits and saves use the normal Scene::process<SNSplats> traversal.
// Only drawing and camera framing need this traversal over both layer types.
template<class Callback>
void forEachRenderableSplat(Scene& scene, Callback&& visit) {
	scene.root->traverse([&](SceneNode* node) {
		if (auto* splats = dynamic_cast<SNSplats*>(node)) {
			if (auto preview = splats->renderOverride.lock()) {
				preview->visible = splats->visible;
				preview->transform_global = splats->transform_global;
				visit(preview.get());
			} else visit(splats);
		}
		else if (auto* clip = dynamic_cast<TsogSceneNode*>(node)) visit(&clip->renderView());
	});
}
