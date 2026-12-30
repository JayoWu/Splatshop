#pragma once

#include "SpatialSelectAction.h"

struct SphereSelectAction : SpatialSelectAction {
    static const int SPACE_WORLD  = 0;
    static const int SPACE_SCREEN = 1;

    inline static int space = SPACE_SCREEN;
    inline static float size_world = 1.0f;
    inline static float size_screen = 0.3f;

    void update() override {
        auto editor=SplatEditor::instance;
        const bool down=Runtime::mouseEvents.isLeftDown;
        if (!down && stroke) finish(*editor);
        if (!(editor->deviceState.hovered_depth>0 && editor->deviceState.hovered_depth<Infinity)) {
            if (!stroke) clearPreview(*editor);
            return;
        }
        const auto center=editor->deviceState.hovered_pos;
        const float radius=space==SPACE_WORLD ? size_world : editor->deviceState.hovered_depth*size_screen/2.f;
        sphere(*editor,center,radius,down);

        auto point=[&](int i) {
            const float angle=6.2831853f*float(i)/32.f;
            return vec3(radius*cosf(angle),radius*sinf(angle),0.f);
        };
        for (int i=0;i<32;++i) {
            const vec3 a=point(i),b=point(i+1);
            editor->drawLine(center+a,center+b,0xffff0000);
            editor->drawLine(center+vec3(0,a.x,a.y),center+vec3(0,b.x,b.y),0xff0000ff);
            editor->drawLine(center+vec3(a.x,0,a.y),center+vec3(b.x,0,b.y),0xff00ff00);
        }
    }

    void stop() override {
        auto& editor=*SplatEditor::instance;
        finish(editor);
        editor.settings.brush.mode=BRUSHMODE::NONE;
    }

    void makeToolbarSettings() override {
        ImGui::TextUnformatted("Space");
        ImGui::SameLine();
        ImGui::RadioButton("World",&space,SPACE_WORLD);
        ImGui::SameLine();
        ImGui::RadioButton("Screen",&space,SPACE_SCREEN);
        ImGui::SameLine();
        ImGui::TextUnformatted("Size");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.f);
        if (space==SPACE_WORLD) ImGui::SliderFloat("##worldRadius",&size_world,.01f,10.f,"%.2f");
        else ImGui::SliderFloat("##screenSize",&size_screen,.01f,1.f,"%.2f");
    }
};
