#pragma once
#include "editor/EditorAccess.h"
#include "mesh_proxy/SelectionBox.h"
#include "ImGuizmo.h"

namespace splat_editor {
inline mesh_proxy::SelectionBox parseBox(const Json& b) {
    mesh_proxy::SelectionBox box{readVec(b.at("center")),readVec(b.at("size"))};
    if (b.contains("degrees")) {
        auto angles=readVec(b.at("degrees"));
        glm::vec3 scale(1);
        glm::mat4 matrix(1);
        ImGuizmo::RecomposeMatrixFromComponents(&box.center.x,&angles.x,&scale.x,&matrix[0][0]);
        box.setRotation(glm::mat3(matrix));
    }
    return box;
}

} // namespace splat_editor
