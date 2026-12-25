#pragma once
#include <functional>

namespace splat_editor { class EditorApi; }
namespace assistant {
class Session;

void drawTasks(bool& open, Session& session, const splat_editor::EditorApi& api,
               bool toolsEnabled, const std::function<void()>& approval);
void releaseTaskImages();
} // namespace assistant
