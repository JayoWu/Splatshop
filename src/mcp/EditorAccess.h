#pragma once
#include "Tools.h"
#include <memory>
#include <filesystem>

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
void selectionTools(Registry&, SplatEditor*);
void cameraTools(Registry&, SplatEditor*);
std::filesystem::path resolveFile(const Json& p, bool writing, bool allowDirectory=false);
void setLayerTransform(SplatEditor& e, const std::shared_ptr<SceneNode>& layer, const glm::mat4& matrix);
void depthTool(Registry& registry, SplatEditor* editor);
} // namespace splat_mcp
