#pragma once
#include "InputAction.h"
#include "editor/selection/SelectionEdit.h"

// A pointer gesture owns only its GPU preview until release. Changes to
// persistent flags and the undo stack always go through SpatialStroke.
struct SpatialSelectAction : InputAction {
    using Shape=splat_editor::SpatialShape;
    using Kind=splat_editor::ShapeKind;
    using Mode=splat_editor::SpatialMode;
    using Pixel=splat_editor::ScreenPoint;
    std::unique_ptr<splat_editor::SpatialStroke> stroke;
    Pixel previous{};
    bool highlighted=false;
    bool reported=false;

    static Pixel pixel(float x,float y) {
        return splat_editor::desktopPoint(x,y,float(GLRenderer::height));
    }

    static void intersectionSettings() {
        auto& intersection=SplatEditor::instance->settings.brush.intersectionmode;
        int setting=int(intersection);
        ImGui::TextUnformatted("Hit test");
        ImGui::SameLine();
        ImGui::RadioButton("Center",&setting,BRUSH_INTERSECTION_CENTER);
        ImGui::SameLine();
        ImGui::RadioButton("Border",&setting,BRUSH_INTERSECTION_BORDER);
        intersection=setting;
    }

    void rectangle(SplatEditor& editor,Mode mode,Pixel first,Pixel last,bool border) {
        Shape shape;
        shape.kind=Kind::Rectangle;
        shape.border=border;
        shape.count=2;
        shape.points[0]=first;
        shape.points[1]=last;
        sample(editor,mode,shape,true);
    }

    void brush(SplatEditor& editor,Mode mode,Pixel point,float radius,bool border,float minSize,bool down) {
        Shape shape;
        shape.kind=Kind::Brush;
        shape.border=border;
        shape.minSplatSizePx=minSize;
        shape.radius=radius;
        if (stroke) shape.points[shape.count++]=previous;
        shape.points[shape.count++]=point;
        sample(editor,mode,shape,down);
        previous=point;
    }

    void sphere(SplatEditor& editor,vec3 center,float radius,bool down) {
        Shape shape;
        shape.kind=Kind::Sphere;
        shape.centerX=center.x;
        shape.centerY=center.y;
        shape.centerZ=center.z;
        shape.radius=radius;
        sample(editor,Mode::Add,shape,down);
    }

    void clearPreview(SplatEditor& editor) {
        if (!highlighted) return;
        highlighted=false;
        try { splat_editor::previewSpatial(editor,Mode::Add,nullptr); }
        catch (const std::exception& error) { println(stderr,"Selection preview skipped: {}",error.what()); }
    }

    void sample(SplatEditor& editor,Mode mode,const Shape& shape,bool down) {
        try {
            highlighted=true;
            if (!down) splat_editor::previewSpatial(editor,mode,&shape);
            else {
                if (!stroke) stroke=std::make_unique<splat_editor::SpatialStroke>(editor,mode);
                stroke->sample(shape,true);
            }
            reported=false;
        } catch (const std::exception& error) {
            stroke.reset();
            clearPreview(editor);
            if (!reported) println(stderr,"Selection skipped: {}",error.what());
            reported=true;
        }
    }

    void finish(SplatEditor& editor) {
        if (stroke) {
            try {
                stroke->commit();
                highlighted=false;
            } catch (const std::exception& error) {
                println(stderr,"Selection skipped: {}",error.what());
            }
            stroke.reset();
        }
        clearPreview(editor);
    }
};
