#pragma once
#include "editor/Schema.h"
#include <memory>
#include <filesystem>

struct SplatEditor;
struct SceneNode;
struct SNSplats;
namespace splat_editor {
void registerEditorTools(EditorApi& api,SplatEditor* editor);
void proxyTools(EditorApi& registry,SplatEditor* editor);
void selectorTools(EditorApi& registry,SplatEditor* editor);
Json layerState(SceneNode& node);
Json sceneState(SplatEditor& e);
Json cameraState(SplatEditor& e);
std::shared_ptr<SceneNode> layerById(SplatEditor& e, const Json& args);
void ensureFree(SplatEditor& e);
void requireEditableScene(SplatEditor& e);
void editTools(EditorApi& registry, SplatEditor* editor);
void projectTools(EditorApi& registry, SplatEditor* editor);
void experimentTools(EditorApi&, SplatEditor*);
std::filesystem::path experimentFile(const Json& p);
void selectionTools(EditorApi&, SplatEditor*);
void cameraTools(EditorApi&, SplatEditor*);
std::filesystem::path resolveFile(const Json& p, bool writing, bool allowDirectory=false);
void setLayerTransform(SplatEditor& e, const std::shared_ptr<SceneNode>& layer, const glm::mat4& matrix);
Json renderState(SplatEditor& e);
void setRenderer(SplatEditor& e,const std::string& renderer);
void hybridTools(EditorApi&, SplatEditor*);
void renderTools(EditorApi&, SplatEditor*);
std::filesystem::path assetRoot();
std::filesystem::path assetPath(const std::string& input,const std::filesystem::path& root,bool gltf);
void depthTool(EditorApi& registry, SplatEditor* editor);
} // namespace splat_editor
