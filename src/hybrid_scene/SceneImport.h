#pragma once

#include <filesystem>
#include <memory>
#include <vector>

struct SplatEditor;
struct SceneNode;
// Decode without changing the live scene. Used to stage a project before replacement.
std::vector<std::shared_ptr<SceneNode>> readSceneLayers(const std::filesystem::path& path,
                                                       const std::filesystem::path& gltfRoot = {});

// Stage and validate an entire project before replacing any live layers.
void openSceneProject(SplatEditor& editor, const std::filesystem::path& file, bool replace);

// Adds an asset to the current scene. Reports unsupported or unreadable input by exception.
void importSceneAsset(SplatEditor& editor, const std::filesystem::path& path);
