#pragma once

#include "SpatialSelectAction.h"

struct RectSelectAction : SpatialSelectAction {
    Mode mode=Mode::Replace;

    void start() override {
        auto& rect=SplatEditor::instance->settings.rectselect;
        rect.active=true;
        rect.startpos_specified=false;
    }

    void update() override {
        auto& editor=*SplatEditor::instance;
        auto& rect=editor.settings.rectselect;
        auto& mouse=Runtime::mouseEvents;
        if (mouse.isLeftDownEvent()) {
            rect.start={mouse.pos_x,mouse.pos_y};
            rect.startpos_specified=true;
            rect.unselecting=Runtime::keyStates[342]!=0;
            mode=rect.unselecting ? Mode::Subtract : Runtime::keyStates[340] ? Mode::Add : Mode::Replace;
        }
        if (!rect.startpos_specified) return;
        rect.end={mouse.pos_x,mouse.pos_y};
        const auto a=pixel(rect.start.x,rect.start.y),b=pixel(rect.end.x,rect.end.y);
        rectangle(editor,mode,a,b,editor.settings.brush.intersectionmode==BRUSH_INTERSECTION_BORDER);
        if (!mouse.isLeftDown) {
            finish(editor);
            rect.startpos_specified=false;
            return;
        }

        ImGui::GetForegroundDrawList()->AddRect(
            {std::min(a.x,b.x),std::min(a.y,b.y)},{std::max(a.x,b.x),std::max(a.y,b.y)},
            IM_COL32(255,255,255,127),0.f,0,3.f);
    }

    void stop() override {
        auto& editor=*SplatEditor::instance;
        finish(editor);
        editor.settings.rectselect={};
    }

    void makeToolbarSettings() override { intersectionSettings(); }
};
