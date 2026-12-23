#include "SplatEditor.h"
#include "BoxTool.h"
#include "Control.h"
#include "ImGuizmo.h"
#include <chrono>

namespace mesh_proxy {
namespace {
const auto mint = ImVec4(0.33f, 0.93f, 0.73f, 1.0f);
const auto amber = ImVec4(1.0f, 0.79f, 0.30f, 1.0f);
}

SelectionBox BoxTool::atViewTarget() {
    const auto& controls = *Runtime::controls;
    float side = glm::max(0.0001f, float(controls.radius) * 0.45f);
    return {vec3(controls.target), vec3(side)};
}

BoxTool::BoxTool(const std::shared_ptr<SNSplats>& node, std::vector<SelectionBox> initial)
    : source(node), boxes(std::move(initial)), defaults(boxes) {
    if (!node || !node->visible || node->locked || node->splats || !node->dmng.data.count)
        throw std::runtime_error("Select a loaded, visible, unlocked static 3DGS layer.");
    if (boxes.empty() || boxes.size() > maxBoxes)
        throw std::runtime_error("Expected 1 to 16 selection boxes.");
    total = node->dmng.data.count;
    membership.allocate(total);
    counter.allocate(sizeof(unsigned));
}

BoxTool::~BoxTool() { gizmo.cancel(); }

BoxSelection BoxTool::selection() const { return {boxes,active,highlight}; }

void BoxTool::replace(BoxSelection value) {
    if (gizmo.dragging) throw std::runtime_error("Finish the current box drag first.");
    if (value.boxes.empty() || value.boxes.size()>maxBoxes || value.active<0 ||
        value.active>=int(value.boxes.size())) throw std::invalid_argument("Invalid box selection.");
    for (auto& box:value.boxes)
        if (!box.valid()) throw std::invalid_argument("Invalid box dimensions or rotation.");
    boxes=std::move(value.boxes);
    active=value.active;
    highlight=value.highlight;
    dirty=true;
}

bool BoxTool::matches(const SNSplats* node) const {
    return node && source.lock().get() == node && node->visible && !node->locked &&
           !node->splats && node->dmng.data.count == total;
}

const char* BoxTool::unavailable(const SplatEditor& e) {
    if (e.settings.multiView || e.settings.enableStereoFramebufferTest || e.ovr->isActive())
        return "Switch to a single desktop view to edit boxes.";
    if (e.settings.renderSoA || e.settings.renderBandwidth || e.settings.renderFragIntersections)
        return "Turn off SoA, bandwidth and fragment diagnostics to preview boxes.";
    if (e.cameraStudio->isOpen()) return "Close Camera Studio to edit boxes.";
    if (e.state.currentAction) return "Finish the current tool or resume box editing.";
    if (e.settings.hideGUI) return "Show the interface to edit boxes.";
    return nullptr;
}

bool BoxTool::input(SplatEditor& e) {
    if (unavailable(e)) {
        gizmo.cancel();
        return false;
    }
    auto& io = ImGui::GetIO();
    bool handled = false;
    auto& box = boxes[active];
    if (!io.WantCaptureKeyboard && !io.KeyCtrl && !io.KeyAlt && !e.areShortcutsDisabled()) {
        int key[] = {GLFW_KEY_T, GLFW_KEY_R, GLFW_KEY_S};
        for (int i = 0; i < 3; ++i) {
            if (Runtime::getKeyAction(key[i]) == GLFW_PRESS) {
                if (!gizmo.dragging) gizmo.operation = i;
                handled = true;
            }
        }
        if (!gizmo.dragging && !io.WantCaptureMouse && Runtime::getKeyAction(GLFW_KEY_P) == GLFW_PRESS) {
            auto pos = vec3(e.deviceState.hovered_pos);
            if (e.deviceState.hovered_depth > 0 && std::isfinite(e.deviceState.hovered_depth) &&
                std::isfinite(glm::dot(pos,pos))) {
                box.center = pos;
                dirty = true;
            }
            handled = true;
        }
    }
    bool grabbed = gizmo.dragging;
    dirty |= gizmo.manipulate(box, mat4(GLRenderer::camera->view), mat4(GLRenderer::camera->proj),
                             Runtime::leftPressPosition);
    if (grabbed || gizmo.dragging || io.WantCaptureMouse || io.WantCaptureKeyboard) {
        auto& controls = *Runtime::controls;
        controls.isLeftDown = controls.isRightDown = controls.isMiddleDown = false;
        controls.mousePos = {Runtime::mouseEvents.pos_x, Runtime::mouseEvents.pos_y};
        return true;
    }
    return handled;
}

void BoxTool::draw() const {
    auto vp = mat4(GLRenderer::camera->proj) * mat4(GLRenderer::camera->view);
    for (int i = 0; i < int(boxes.size()); ++i)
        if (i != active) BoxGizmo::outline(boxes[i], vp, false);
    BoxGizmo::outline(boxes[active], vp, true);
}

void BoxTool::refresh(const SNSplats& node, CudaModularProgram& program) {
    if (!matches(&node)) throw std::runtime_error("Box source changed. Select the layer again.");
    if (!dirty && transform == node.transform_global && epoch == node.indexEpoch &&
        revision == node.contentRevision) return;
    if (!program.kernels.contains("selectProxyBoxes"))
        throw std::runtime_error("Cannot compile the Mesh Proxy box kernel.");
    auto start = std::chrono::steady_clock::now();
    BoxQuery query{};
    for (auto& box : boxes) {
        if (!box.valid()) throw std::runtime_error("Invalid selection box.");
        query.regions[query.count++] = box.region();
    }
    transform = node.transform_global;
    auto* positions = node.dmng.data.position;
    auto* flags = node.dmng.data.flags;
    unsigned deleted = FLAGS_DELETED;
    checkProxyCuda(cuMemsetD32(counter.ptr, 0, 1));
    program.launch("selectProxyBoxes", {&total, &positions, &flags, &deleted, &transform,
                   &query, &membership.ptr, &counter.ptr}, total);
    // The full mask stays on the device until the user requests a build.
    checkProxyCuda(cuMemcpyDtoH(&selected, counter.ptr, sizeof(selected)));
    lastMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now()-start).count();
    revision = node.contentRevision;
    epoch = node.indexEpoch;
    dirty = false;
}

const unsigned char* BoxTool::mask(const SNSplats* node) const {
    if (dirty || !matches(node) || epoch != node->indexEpoch || revision != node->contentRevision ||
        transform != node->transform_global) return nullptr;
    return reinterpret_cast<const unsigned char*>(membership.ptr);
}

std::vector<unsigned char> BoxTool::snapshot(const SNSplats& node) const {
    if (!mask(&node)) throw std::runtime_error("Box preview needs a refresh.");
    return download(mask(&node), total);
}

void BoxTool::panel(SplatEditor& e) {
    if (auto reason = unavailable(e)) {
        ImGui::TextWrapped("%s",reason);
        if (e.state.currentAction && ImGui::Button("Resume box editing")) e.setAction(nullptr);
        return;
    }
    ImGui::Separator();
    ImGui::TextColored(selected ? mint : amber, "%u / %u splats",selected,total);
    ImGui::SameLine();
    ImGui::TextDisabled("%.2f%%   %.2f ms", 100.0f*float(selected)/float(total), lastMs);
    ImGui::Checkbox("Highlight inside", &highlight);
    ImGui::SameLine();
    ImGui::TextDisabled("%d active box%s", int(boxes.size()), boxes.size()==1 ? "" : "es");
    ImGui::PushItemWidth(110);
    if (ImGui::BeginCombo("##activeBox",std::format("Box {}",active+1).c_str())) {
        for (int i = 0; i < int(boxes.size()); ++i)
            if (ImGui::Selectable(std::format("Box {}",i+1).c_str(),active==i)) active = i;
        ImGui::EndCombo();
    }
    ImGui::PopItemWidth();
    if (boxes.size() < maxBoxes) {
        ImGui::SameLine();
        if (ImGui::Button("Add")) {
            boxes.push_back(atViewTarget());
            active = int(boxes.size()) - 1;
            dirty = true;
        }
    }
    if (boxes.size() > 1) {
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
            boxes.erase(boxes.begin()+active);
            active = std::min(active,int(boxes.size())-1);
            dirty = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset all")) {
        boxes = defaults;
        active = 0;
        dirty = true;
    }
    auto& box = boxes[active];
    ImGui::RadioButton("Move [T]", &gizmo.operation, BoxGizmo::Move);
    ImGui::SameLine();
    ImGui::RadioButton("Rotate [R]", &gizmo.operation, BoxGizmo::Rotate);
    ImGui::SameLine();
    ImGui::RadioButton("Scale [S]", &gizmo.operation, BoxGizmo::Scale);

    auto edited = box;
    float step = glm::max(0.00001f, float(Runtime::controls->radius) * 0.001f);
    ImGui::PushItemWidth(-78);
    bool changed = ImGui::DragFloat3("Center", &edited.center.x, step, 0, 0, "%.4f");
    auto matrix = box.matrix();
    vec3 center, angles, scale;
    ImGuizmo::DecomposeMatrixToComponents(&matrix[0][0],&center.x,&angles.x,&scale.x);
    if (ImGui::DragFloat3("Degrees", &angles.x, 0.25f, 0, 0, "%.1f")) {
        scale = vec3(1);
        ImGuizmo::RecomposeMatrixFromComponents(&center.x,&angles.x,&scale.x,&matrix[0][0]);
        edited.setRotation(mat3(matrix));
        changed = true;
    }
    changed |= ImGui::DragFloat3("Size", &edited.size.x, step, 0.0001f, 1e10f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopItemWidth();
    if (changed && edited.valid()) {
        box = edited;
        dirty = true;
    }
    if (ImGui::Button("At view target")) {
        box = atViewTarget();
        dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Frame box")) {
        Runtime::controls->target = box.center;
        Runtime::controls->radius = glm::length(box.size) * 1.25f;
    }
    ImGui::SameLine();
    if (ImGui::Button("Align axes")) {
        box.rotation = glm::quat(1,0,0,0);
        dirty = true;
    }
    ImGui::TextWrapped("Drag the gizmo or edit XYZ. Hover the surface and press P to place the box center.");
    if (boxes.size()>1) ImGui::TextDisabled("All boxes contribute. Overlap counts once.");
    if (!selected && !dirty) ImGui::TextColored(amber, "Empty box selection. Move or enlarge a box.");
    ImGui::Separator();
}
} // namespace mesh_proxy
