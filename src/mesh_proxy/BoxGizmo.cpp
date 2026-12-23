#include "BoxGizmo.h"
#include "imgui.h"
#include "ImGuizmo.h"
#include <initializer_list>

namespace mesh_proxy {

bool BoxGizmo::manipulate(SelectionBox& box, const glm::mat4& view, const glm::mat4& projection,
                          glm::vec2 pressOrigin) {
    constexpr ImGuizmo::OPERATION ops[]{ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE};
    auto& io = ImGui::GetIO();
    const auto display = io.DisplaySize;
    auto world = box.matrix();
    if ((projection * view * world[3]).w <= 0.0001f) {
        cancel();
        return false;
    }
    ImGuizmo::SetID(9352);
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList());
    ImGuizmo::SetRect(0, 0, display.x, display.y);
    ImGuizmo::SetGizmoSizeClipSpace(0.135f);
    // Prevent starting a drag through the floating panels. Once grabbed,
    // keep the active handle until mouse-up even if the cursor crosses a panel.
    bool blocked = !dragging && ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow)
                   && ImGui::IsMouseClicked(0);
    if (blocked) ImGuizmo::Enable(false);
    // A quick drag can move past the handle before ImGui polls the cursor.
    // Hit-test at button-down, then use the live cursor for all other input.
    const auto cursor = io.MousePos;
    if (!dragging && ImGui::IsMouseClicked(0) && pressOrigin.x >= 0 && pressOrigin.y >= 0)
        io.MousePos = {pressOrigin.x, pressOrigin.y};
    bool changed = ImGuizmo::Manipulate(&view[0][0], &projection[0][0], ops[operation],
                                        ImGuizmo::LOCAL, &world[0][0]);
    io.MousePos = cursor;
    if (blocked) ImGuizmo::Enable(true);
    dragging = ImGuizmo::IsUsing();
    ImGuizmo::SetGizmoSizeClipSpace(0.1f);
    ImGuizmo::SetID(-1);
    if (!changed) return false;

    SelectionBox result = box;
    if (operation == Move) {
        result.center = glm::vec3(world[3]);
    } else if (operation == Scale) {
        for (int i = 0; i < 3; ++i)
            result.size[i] = glm::max(glm::length(glm::vec3(world[i])), 0.0001f);
    } else {
        glm::mat3 axes(world);
        for (int i = 0; i < 3; ++i) axes[i] = glm::normalize(axes[i]);
        result.setRotation(axes);
    }
    if (!result.valid()) return false;
    box = result;
    return true;
}

void BoxGizmo::cancel() {
    if (dragging) {
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
        dragging = false;
    }
}

void BoxGizmo::outline(const SelectionBox& box, const glm::mat4& viewProjection, bool active) {
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto display = ImGui::GetIO().DisplaySize;
    const auto mvp = viewProjection * box.matrix();
    const auto color = active ? IM_COL32(255,201,75,255) : IM_COL32(112,246,202,192);
    auto screen = [&](glm::vec4 p) {
        return ImVec2((1 + p.x / p.w) * display.x * 0.5f, (1 - p.y / p.w) * display.y * 0.5f);
    };
    glm::vec4 corners[8];
    for (int i = 0; i < 8; ++i) {
        corners[i] = mvp * glm::vec4(i&1 ? 0.5f : -0.5f, i&2 ? 0.5f : -0.5f,
                                     i&4 ? 0.5f : -0.5f, 1);
    }
    for (int i = 0; i < 8; ++i) {
        for (int bit : {1,2,4}) {
            if (i & bit) continue;
            auto a = corners[i], b = corners[i|bit];
            // Clip in homogeneous space so a box straddling the camera
            // doesn't mirror its rear edges into the visible viewport.
            bool visible = true;
            auto clip = [&](float x, float y) {
                if (x < 0 && y < 0) visible = false;
                else if (x < 0) a = glm::mix(a,b,x/(x-y));
                else if (y < 0) b = glm::mix(b,a,y/(y-x));
            };
            clip(a.w-0.0001f,b.w-0.0001f);
            for (int k = 0; k < 2 && visible; ++k) {
                clip(a.w+a[k],b.w+b[k]);
                clip(a.w-a[k],b.w-b[k]);
            }
            if (!visible) continue;
            auto p = screen(a), q = screen(b);
            draw->AddLine(p,q,IM_COL32(11,23,32,165),active ? 4.0f : 2.5f);
            draw->AddLine(p,q,color,active ? 2.0f : 1.0f);
        }
        auto p = corners[i];
        if (active && p.w > 0 && glm::abs(p.x) < p.w && glm::abs(p.y) < p.w)
            draw->AddCircleFilled(screen(p),3.5f,color,10);
    }
}
} // namespace mesh_proxy
