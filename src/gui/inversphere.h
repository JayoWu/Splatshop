#pragma once

#include "RenderControls.h"
#include "editor/EditorRuntime.h"
#include <algorithm>
#include <cmath>

namespace splat_render {

// A desktop view bookmark only. Neither framing nor sliders edit scene data.
struct InverspherePanel {
    using Json = splat_editor::Json;
    Json savedCamera, savedRender;
    bool toolbar=false, editing=false;
    std::string error;

    struct FoldPlayback {
        bool playing=false;
        float start=0, goal=0, elapsed=0, lastAmount=0;
        int style=INVERSPHERE_NATURAL;

        void begin(const SphereInversionSettings& sphere, float end) {
            style=sphere.style;
            start=lastAmount=sphere.amount;
            goal=end;
            elapsed=0;
            playing=start!=goal;
        }

        void advance(SplatEditor& editor) {
            if (!playing) return;
            const auto& sphere=editor.settings.inversphere;
            // A manual edit or an external render_set takes priority over playback.
            if (editor.settings.splatRenderer!=SPLATRENDERER_INVERSPHERE ||
                sphere.amount!=lastAmount || sphere.style!=style) {
                playing=false;
                return;
            }
            elapsed+=ImGui::GetIO().DeltaTime;
            const float duration=std::max(0.25f,3.0f*std::abs(goal-start));
            const float t=std::min(1.0f,elapsed/duration);
            const float amount=t>=1 ? goal : std::clamp(start+(goal-start)*t*t*(3.0f-2.0f*t),0.0f,1.0f);
            editor.editorRuntime->api().invoke("render_set",{{"inversphere",{{"amount",amount}}}});
            lastAmount=sphere.amount;
            if (t>=1) playing=false;
        }
    } playback;

    void autoFit(SplatEditor& editor) {
        const auto& api=editor.editorRuntime->api();
        const auto previous=api.read("splatshop://render/state").at("inversphere");
        api.invoke("render_set",{{"inversphere",{{"autoFit",true},{"amount",1}}}});
        try {
            // The subject lies on the far hemisphere after inversion.
            frame(editor,false,editor.settings.inversphere.style!=INVERSPHERE_CRYSTAL);
        } catch (...) {
            api.invoke("render_set",{{"inversphere",previous}});
            throw;
        }
    }

    void frame(SplatEditor& editor, bool fromCamera, bool opposite=false) {
        playback.playing=false;
        const auto& api=editor.editorRuntime->api();
        auto orbit=*Runtime::controls;
        auto& s=editor.settings;
        const auto& b=s.inversphere;
        glm::dvec3 center(b.centerX,b.centerY,b.centerZ);
        double radius=b.radius;
        Json render={{"grid",false},{"axes",false}};
        Json camera=Json::object();
        if (fromCamera) {
            // Use the same yaw / pitch composition as the actual viewport.
            orbit.update();
            center=glm::dvec3(orbit.world[3]);
            radius=(b.style==INVERSPHERE_NATURAL?0.35:0.6)*orbit.radius;
            render["inversphere"]={{"center",{center.x,center.y,center.z}},{"radius",radius},
                                   {"farDistance",0},{"amount",1}};
        }
        if (fromCamera || opposite) {
            // View the hemisphere that contains the original orbit target.
            camera["yaw"]=std::remainder(orbit.yaw+glm::pi<double>(),2*glm::pi<double>());
            camera["pitch"]=-orbit.pitch;
        }
        // Fit the silhouette of a sphere, accounting for perspective and portrait views.
        const double aspect=double(GLRenderer::width)/std::max(1,GLRenderer::height);
        const double tangent=0.82*std::min(1.0,aspect)*std::tan(glm::radians(GLRenderer::camera->fovy)*0.5);
        camera["target"]={center.x,center.y,center.z};
        camera["radius"]=std::max(radius*std::sqrt(1.0+1.0/(tangent*tangent)),
                                  radius+GLRenderer::camera->near*1.01);
        Json original={{"target",{orbit.target.x,orbit.target.y,orbit.target.z}},{"radius",orbit.radius},
                       {"yaw",orbit.yaw},{"pitch",orbit.pitch}};
        api.validate("camera_set",original);
        api.validate("camera_set",camera);
        const Json previous={{"renderer","3dgs"},{"grid",s.showGrid},{"axes",s.showAxes}};
        api.invoke("render_set",render);
        api.invoke("camera_set",camera);
        if (savedCamera.is_null()) {
            savedCamera=std::move(original);
            savedRender=previous;
        }
        // Keep the sphere unobstructed at 720p. Return these panels on exit.
        if (s.showToolbar) { toolbar=true; s.showToolbar=false; }
        if (s.showEditing) { editing=true; s.showEditing=false; }
    }

    void restore(SplatEditor& editor) {
        playback.playing=false;
        const auto& api=editor.editorRuntime->api();
        api.invoke("render_set",savedRender);
        api.invoke("camera_set",savedCamera);
        savedCamera=nullptr;
        savedRender=nullptr;
    }

    // The right end of the horizontal toolbar is clipped in small windows.
    void menu(SplatEditor& editor) {
        if (!ImGui::BeginMenu("Render")) return;
        auto& s=editor.settings;
        const bool recording=editor.cameraStudio->inspect().recording;
        for (const auto& backend:backends) {
            const auto reason=backend.resolutionError(GLRenderer::width,GLRenderer::height);
            if (ImGui::MenuItem(backend.label,nullptr,s.splatRenderer==backend.code,!reason && !recording))
                select(s,backend,GLRenderer::width,GLRenderer::height);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",reason?reason:backend.description);
        }
        if (!savedCamera.is_null()) {
            ImGui::Separator();
            const bool available=!get(SPLATRENDERER_3DGS).resolutionError(GLRenderer::width,GLRenderer::height);
            if (ImGui::MenuItem("Restore original 3DGS view",nullptr,false,available && canFrame(editor) && !recording))
                restore(editor);
        }
        ImGui::EndMenu();
    }

    static bool canFrame(SplatEditor& editor) {
        return !editor.ovr->isActive() && !editor.cameraStudio->isOpen();
    }

    void draw(SplatEditor& editor) {
        if (editor.settings.splatRenderer!=SPLATRENDERER_INVERSPHERE) {
            playback.playing=false;
            if (toolbar) { editor.settings.showToolbar=true; toolbar=false; }
            if (editing) { editor.settings.showEditing=true; editing=false; }
            return;
        }
        ImGui::SetNextWindowPos({12,118},ImGuiCond_Appearing);
        ImGui::SetNextWindowCollapsed(false,ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints({326,0},{326,std::max(160.0f,ImGui::GetIO().DisplaySize.y-130)});
        ImGui::SetNextWindowSize({326,0},ImGuiCond_Always);
        const bool visible=ImGui::Begin("Inversphere",nullptr,ImGuiWindowFlags_NoSavedSettings);
        try {
            if (editor.cameraStudio->inspect().recording) {
                playback.playing=false;
                if (visible) ImGui::TextWrapped("Inversphere controls are locked during recording.");
            } else {
                if (visible) controls(editor);
                playback.advance(editor);
            }
        } catch (const std::exception& ex) {
            playback.playing=false;
            error=ex.what();
        }
        if (visible && !error.empty()) ImGui::TextWrapped("%s",error.c_str());
        ImGui::End();
    }

    void controls(SplatEditor& editor) {
        const auto& api=editor.editorRuntime->api();
        const auto& s=editor.settings;
        int style=s.inversphere.style;
        ImGui::RadioButton("Natural",&style,INVERSPHERE_NATURAL);
        ImGui::SameLine();
        ImGui::RadioButton("Glass",&style,INVERSPHERE_GLASS);
        ImGui::SameLine();
        ImGui::RadioButton("Crystal",&style,INVERSPHERE_CRYSTAL);
        const bool natural=style==INVERSPHERE_NATURAL;
        const bool crystal=style==INVERSPHERE_CRYSTAL;
        if (style!=s.inversphere.style) {
            playback.playing=false;
            api.invoke("render_set",{{"inversphere",{{"style",natural?"natural":crystal?"crystal":"glass"}}}});
            error.clear();
        }
        if (crystal) ImGui::TextWrapped("Keep splats in place inside the sphere and hide the outside. Auto fit uses the selection or visible Gaussians.");
        else if (natural) ImGui::TextWrapped("Invert the scene. Nearby splats can extend beyond the reference radius.");
        else ImGui::TextWrapped("Invert the outside of the sphere into a glass shell. Nearby splats are clipped.");
        control(canFrame(editor),[&]{
            if (ImGui::Button("Auto fit")) { autoFit(editor); error.clear(); }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Use selected splats, or visible Gaussians if none are selected.\nView the subject from the opposite side after inversion.");
            ImGui::SameLine();
            if (ImGui::Button("Fit sphere")) { frame(editor,false); error.clear(); }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Frame the current center and radius without recomputing them.");
            ImGui::SameLine();
            control(!savedCamera.is_null(),[&]{
                if (ImGui::Button("Restore 3DGS")) { restore(editor); error.clear(); }
            });
            if (!crystal) {
                if (ImGui::Button("From camera")) { frame(editor,true); error.clear(); }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Use the current eye as the center and frame the original subject.");
            }
        });
        if (s.splatRenderer!=SPLATRENDERER_INVERSPHERE) return;
        if (!canFrame(editor)) ImGui::TextWrapped("Close Camera Studio and use desktop mode to frame.");
        auto b=s.inversphere;
        const auto clamp=ImGuiSliderFlags_AlwaysClamp;
        Json patch=Json::object();
        ImGui::PushItemWidth(176);
        if (ImGui::CollapsingHeader("Sphere",ImGuiTreeNodeFlags_DefaultOpen))
            sphereControls(b,patch);
        playbackControls(b,patch);
        if (ImGui::CollapsingHeader("Splat filtering",ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::SliderFloat("Floater filter",&b.floaterFilter,0,1,"%.2f",clamp))
                patch["floaterFilter"]=b.floaterFilter;
            if (ImGui::SliderFloat("Stretch limit",&b.stretchLimit,0,1,"%.2f",clamp))
                patch["stretchLimit"]=b.stretchLimit;
        }
        if (!natural && ImGui::CollapsingHeader("Optics",ImGuiTreeNodeFlags_DefaultOpen))
            opticsControls(b,patch);
        ImGui::PopItemWidth();
        if (!patch.empty()) {
            api.invoke("render_set",{{"inversphere",patch}});
            error.clear();
        }
    }

    static void sphereControls(SphereInversionSettings& b, Json& patch) {
        const auto clamp=ImGuiSliderFlags_AlwaysClamp;
        const float step=std::max(0.00001f,b.radius*0.005f);
        const bool crystal=b.style==INVERSPHERE_CRYSTAL;
        float center[]={b.centerX,b.centerY,b.centerZ};
        if (ImGui::DragFloat3("Center",center,step,-1e9f,1e9f,"%.4f",clamp))
            patch["center"]={center[0],center[1],center[2]};
        const float limit=!crystal && b.farDistance>0 ? std::nextafter(b.farDistance,0.0f) : 1e9f;
        if (ImGui::DragFloat("Radius",&b.radius,step,1e-6f,limit,"%.5f",clamp)) {
            patch["radius"]=b.radius;
            // A hidden far limit from a previous style must not block a larger crystal.
            if (crystal && b.farDistance>0 && b.radius>=b.farDistance) patch["farDistance"]=0;
        }
        ImGui::TextDisabled("World units. Ctrl-click a value to type.");
        if (crystal) {
            if (ImGui::Checkbox("Selection only",&b.selectionOnly)) patch["selectionOnly"]=b.selectionOnly;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Show only selected Gaussians in this crystal. An empty selection leaves an empty shell.");
            return;
        }
        bool infinite=b.farDistance==0;
        if (ImGui::Checkbox("Infinite far distance",&infinite))
            patch["farDistance"]=b.farDistance=infinite?0.0f:std::min(1e9f,10*b.radius);
        if (!infinite && ImGui::DragFloat("Far distance",&b.farDistance,step*5,
                                          std::nextafter(b.radius,1e9f),1e9f,"%.5f",clamp))
            patch["farDistance"]=b.farDistance;
        if (ImGui::DragFloat("Compression",&b.compression,0.1f,0,1e9f,"%.2f",clamp))
            patch["compression"]=b.compression;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zero gives standard sphere inversion with an infinite far distance.");
    }

    void playbackControls(SphereInversionSettings& b, Json& patch) {
        const bool crystal=b.style==INVERSPHERE_CRYSTAL;
        if (ImGui::SliderFloat("Amount",&b.amount,0,1,"%.2f",ImGuiSliderFlags_AlwaysClamp)) patch["amount"]=b.amount;
        if (ImGui::IsItemActive()) playback.playing=false;
        control(b.amount<1 && !(playback.playing && playback.goal==1),[&]{
            if (ImGui::Button(crystal?"Apply":"Fold")) playback.begin(b,1);
        });
        ImGui::SameLine();
        control(b.amount>0 && !(playback.playing && playback.goal==0),[&]{
            if (ImGui::Button(crystal?"Fade out":"Unfold")) playback.begin(b,0);
        });
        ImGui::SameLine();
        control(playback.playing,[&]{
            if (ImGui::Button("Stop")) playback.playing=false;
        });
    }

    static void opticsControls(SphereInversionSettings& b, Json& patch) {
        const auto clamp=ImGuiSliderFlags_AlwaysClamp;
        if (ImGui::SliderFloat("Glass strength",&b.glass,0,1,"%.2f",clamp))
            patch["glass"]=b.glass;
        if (ImGui::SliderFloat("Refraction (IOR)",&b.ior,1,2,"%.2f",clamp)) patch["ior"]=b.ior;
        if (ImGui::SliderFloat("Dispersion",&b.dispersion,0,1,"%.2f",clamp)) patch["dispersion"]=b.dispersion;
        if (ImGui::Combo("Environment",&b.environment,"Studio\0Dark\0"))
            patch["environment"]=b.environment==0?"studio":"dark";
    }
};
} // namespace splat_render
