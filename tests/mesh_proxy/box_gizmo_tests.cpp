#include "mesh_proxy/BoxGizmo.h"
#include "imgui.h"
#include "ImGuizmo.h"
#include <cstdio>
#include <stdexcept>

using namespace mesh_proxy;
using glm::vec3;

void require(bool condition, const char* label) {
    if (!condition) throw std::runtime_error(label);
}

int main() try {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000, 800};
    unsigned char* pixels;
    int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    // Match the editor's reverse-Z projection. Place the box at viewport center.
    const glm::mat4 view(1);
    const glm::mat4 proj(1.6f,0,0,0, 0,2,0,0, 0,0,0,-1, 0,0,0.1f,0);
    const SelectionBox initial{{0,0,-5},{4,2,1}};
    auto box = initial;
    BoxGizmo gizmo;
    auto frame = [&](float x, float y, bool down, glm::vec2 origin = glm::vec2(-1)) {
        io.MousePos = {x,y};
        io.MouseDown[0] = down;
        ImGui::NewFrame();
        ImGuizmo::BeginFrame();
        gizmo.manipulate(box,view,proj,origin);
        require(io.MousePos.x == x && io.MousePos.y == y,"Cursor leaked outside gizmo");
        BoxGizmo::outline(box,proj*view,true);
        ImGui::Render();
        require(ImGui::GetDrawData()->TotalVtxCount > 0,"Missing box overlay");
    };
    auto drag = [&](int mode, float x0, float y0, float x1, float y1) {
        box = initial;
        gizmo.operation = mode;
        frame(x0,y0,false);
        frame(x0,y0,true);
        require(gizmo.dragging, "Handle did not capture the mouse");
        frame(x1,y1,true);
        frame(x1,y1,false);
        require(!gizmo.dragging && box.valid(), "Release must end the gesture");
    };
    drag(BoxGizmo::Move,500,400,548,424);
    require(glm::length(box.center-vec3(0.3f,-0.15f,-5))<0.001f && box.size==initial.size,
            "Screen translation");
    box = initial;
    frame(500,400,false);
    frame(548,424,true,{500,400});
    require(gizmo.dragging,"Missed a drag that moved before the first frame");
    frame(548,424,false);
    require(!gizmo.dragging && glm::length(box.center-vec3(0.3f,-0.15f,-5))<0.001f,
            "Fast drag must include movement up to release");
    drag(BoxGizmo::Scale,500,400,550,400);
    require(glm::length(box.size-initial.size*1.5f)<0.001f && box.center==initial.center,
            "Uniform scaling");
    drag(BoxGizmo::Rotate,548,352,548,448);
    require(box.center==initial.center && box.size==initial.size &&
            box.region().contains(vec3(0,1.7f,-5)) && !box.region().contains(vec3(1.7f,0,-5)),
            "Rotation must turn a nonuniform box and its selection together");
    auto flat = SelectionBox::bounds({0,0,0},{1,2,0});
    require(flat.valid() && flat.region().contains({0,0,0}) && flat.region().contains({1,2,0}),
            "Inclusive boundaries / thin box");
    flat.size.x = -1;
    require(!flat.valid(),"Reject inverted box");
    ImGui::DestroyContext();
    std::puts("Box gizmo drag, rotation, scale and containment passed");
    return 0;
} catch (const std::exception& err) {
    std::fprintf(stderr,"%s\n",err.what());
    return 1;
}
