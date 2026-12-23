#pragma once

#include "SelectionBox.h"

namespace mesh_proxy {
// Kept independent of the scene and CUDA so actual mouse gestures can be
// replayed in a standalone ImGui context.
struct BoxGizmo {
    enum Operation { Move, Rotate, Scale };
    int operation = Move;
    bool dragging = false;

    bool manipulate(SelectionBox& box, const glm::mat4& view, const glm::mat4& projection,
                    glm::vec2 pressOrigin = glm::vec2(-1));
    void cancel();
    static void outline(const SelectionBox& box, const glm::mat4& viewProjection, bool active);
};
} // namespace mesh_proxy
