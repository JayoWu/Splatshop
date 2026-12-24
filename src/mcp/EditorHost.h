#pragma once
struct SplatEditor;
namespace splat_editor { class EditorApi; }
namespace splat_mcp {
void printCatalog();
void start(SplatEditor& editor);
void panel(SplatEditor& editor);
void poll(const splat_editor::EditorApi& api);
void stop();
} // namespace splat_mcp
