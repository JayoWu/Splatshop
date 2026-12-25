#pragma once
namespace splat_editor { class EditorApi; }

namespace assistant {
void setup(const splat_editor::EditorApi& api);
bool visible();
bool tasksVisible();
void toggleTasks();
void toggle();
void panel();
void poll();
void shutdown();
} // namespace assistant
