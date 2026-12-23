#pragma once
struct SplatEditor;
namespace splat_mcp {
void printCatalog();
void start(SplatEditor& editor);
void panel(SplatEditor& editor);
void poll();
void stop();
} // namespace splat_mcp
