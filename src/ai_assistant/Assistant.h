#pragma once
struct SplatEditor;

namespace assistant {
void setup(SplatEditor& editor);
bool visible();
void toggle();
void panel();
void poll();
void shutdown();
} // namespace assistant
