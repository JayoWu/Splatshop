#pragma once
#include "editor/EditorApi.h"
#include "imgui.h"

namespace splat_editor {
inline void drawEditorJobs(const EditorApi& api) {
    if (ImGui::TreeNode("Editor jobs")) {
        static Json jobs;
        static std::string jobError;
        const bool refresh=ImGui::Button("Refresh jobs");
        if (refresh) jobError.clear();
        if (refresh || jobs.is_null() || ImGui::GetFrameCount()%20==0)
            jobs=api.invoke("job_list").at("jobs");
        if (!jobError.empty()) ImGui::TextWrapped("%s",jobError.c_str());
        if (jobs.empty()) ImGui::TextDisabled("No jobs in this session");
        for (const auto& job:jobs) {
            int id=job.at("id");
            const auto& state=job.at("status").get_ref<const std::string&>();
            ImGui::PushID(id);
            ImGui::Text("#%d  %s  /  %s",id,job.at("name").get_ref<const std::string&>().c_str(),state.c_str());
            if (state=="running" || state=="cancelling") {
                ImGui::ProgressBar(job.at("progress").get<float>(),{-1,0},job.at("phase").get_ref<const std::string&>().c_str());
                if (state=="running" && ImGui::SmallButton("Cancel job")) {
                    try {
                        api.invoke("job_cancel",{{"id",id}});
                        jobError.clear();
                    } catch (const std::exception& err) { jobError=err.what(); }
                }
            }
            if (state=="failed") ImGui::TextWrapped("%s",job.at("message").get_ref<const std::string&>().c_str());
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
}
} // namespace splat_editor
