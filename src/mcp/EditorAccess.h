#pragma once
#include "Tools.h"
#include <memory>

struct SceneNode;
struct SNSplats;
namespace splat_mcp {
Json layerState(SceneNode& node);
Json sceneState(SplatEditor& e);
Json cameraState(SplatEditor& e);
std::shared_ptr<SceneNode> layerById(SplatEditor& e, const Json& args);
void ensureFree(SplatEditor& e);
void requireEditableScene(SplatEditor& e);
void editTools(Registry& registry, SplatEditor* editor);
void projectTools(Registry& registry, SplatEditor* editor);
void depthTool(Registry& registry, SplatEditor* editor);
} // namespace splat_mcp
