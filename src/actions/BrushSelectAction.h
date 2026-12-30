#pragma once

#include "SpatialSelectAction.h"

struct BrushSelectAction : SpatialSelectAction {
    void update() override {
        auto& editor=*SplatEditor::instance;
        const auto& brush=editor.settings.brush;
        const auto& mouse=Runtime::mouseEvents;
        const auto point=pixel(mouse.pos_x,mouse.pos_y);
        Mode mode;
        ImU32 color;
        switch (brush.mode) {
            case BRUSHMODE::SELECT: mode=Mode::Add; color=IM_COL32(255,0,0,255); break;
            case BRUSHMODE::ERASE: mode=Mode::Erase; color=IM_COL32(0,0,0,255); break;
            case BRUSHMODE::REMOVE_FLAGS: mode=Mode::Restore; color=IM_COL32(0,255,255,255); break;
            default: finish(editor); return;
        }
        drawCursor(point,brush.size,color);

        // Join consecutive frames so fast drags leave no gaps. Include the
        // final mouse position even when the button is released that frame.
        const bool dragging=mouse.isLeftDown || bool(stroke);
        this->brush(editor,mode,point,brush.size,brush.intersectionmode==BRUSH_INTERSECTION_BORDER,
                    brush.minSplatSize,dragging);
        if (!mouse.isLeftDown && stroke) finish(editor);
    }

    void stop() override {
        auto& editor=*SplatEditor::instance;
        finish(editor);
        editor.settings.brush.mode=BRUSHMODE::NONE;
    }

    void makeToolbarSettings() override {
        auto& brush=SplatEditor::instance->settings.brush;
        ImGui::TextUnformatted("Brush radius (px)");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.f);
        ImGui::SliderFloat("##brushRadius",&brush.size,5.f,200.f,"%.1f");
        ImGui::SameLine();
        intersectionSettings();
        ImGui::SameLine();
        ImGui::TextUnformatted("Min splat radius (px)");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.f);
        ImGui::SliderFloat("##minSplatSize",&brush.minSplatSize,0.f,1000.f,"%.1f");
    }

    static void drawCursor(Pixel p,float radius,ImU32 color) {
        auto draw=ImGui::GetForegroundDrawList();
        constexpr int steps=100;
        auto at=[&](int i) {
            const float angle=6.2831853f*float(i)/steps;
            return ImVec2(p.x+radius*cosf(angle),p.y+radius*sinf(angle));
        };
        draw->AddCircle({p.x,p.y},radius,IM_COL32(255,255,255,127),steps,1.f);
        for (int i=0;i<steps;i+=2) draw->AddLine(at(i),at(i+1),color,2.f);
    }
};
