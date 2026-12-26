#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#ifndef GLEW_STATIC
#define GLEW_STATIC
#endif
#include "GL/glew.h"
#include "stb/stb_image.h"
#include "TaskPanel.h"
#include "Session.h"
#include "gui/EditorJobs.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <memory>

namespace assistant {
namespace {
const ImVec4 blue{0.42f,0.78f,1.f,1.f}, green{0.44f,0.88f,0.72f,1.f}, amber{1.f,0.75f,0.44f,1.f};
const ImVec4 accent{0.10f,0.36f,0.59f,1.f};
constexpr const char* stages[]={"Original","Candidate","Result"};
constexpr const char* modes[]={"preview","select","isolate"};

struct Preview {
    GLuint texture=0;
    int width=0, height=0;
    bool attempted=false;

    void load(const std::string& jpeg) {
        if (attempted) return;
        attempted=true;
        DWORD size=DWORD(jpeg.size());
        std::vector<unsigned char> bytes(size);
        if (!size || !CryptStringToBinaryA(jpeg.data(),size,CRYPT_STRING_BASE64,bytes.data(),&size,nullptr,nullptr))
            return;
        int channels;
        if (!stbi_info_from_memory(bytes.data(),int(size),&width,&height,&channels) ||
            width<1 || height<1 || width>2048 || height>2048) return;
        std::unique_ptr<stbi_uc,decltype(&stbi_image_free)> data(
            stbi_load_from_memory(bytes.data(),int(size),&width,&height,&channels,4),&stbi_image_free);
        if (!data) return;
        glCreateTextures(GL_TEXTURE_2D,1,&texture);
        glTextureStorage2D(texture,1,GL_RGBA8,width,height);
        glTextureParameteri(texture,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTextureParameteri(texture,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTextureSubImage2D(texture,0,0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,data.get());
    }

    void draw(float widthLimit,float heightLimit) const {
        const float factor=std::min(widthLimit/width,heightLimit/height);
        ImGui::Image((ImTextureID)(intptr_t)texture,{width*factor,height*factor});
    }
};

// Only the visible set of three images holds GPU resources.
std::array<Preview,3> cache;
int cachedTask=0, cachedStage=-1, cachedAttempt=0;
int selectedTask=0, selectedStage=0, selectedAngle=0, latest=0;

std::string countText(long long count) {
    auto text=std::to_string(count);
    for (int i=int(text.size())-3;i>0;i-=3) text.insert(i,",");
    return text;
}

std::string label(const SelectionTask& t) {
    const auto summary=std::format("#{}   {} / {}    Layer {}",t.id,t.skill,t.mode,t.layer);
    if (t.running) return summary;
    return summary+"    "+(t.state=="preview" ? "Preview restored" : t.state);
}

const char* phase(const SelectionTask& t) {
    if (t.paused) return "Paused";
    if (t.state=="approval") return "Waiting for approval";
    if (!t.running) return t.state.c_str();
    if (t.phase=="before") return "Scanning original";
    if (t.phase=="propose" || t.phase=="observed") return "Planning selection";
    if (t.phase=="candidate") return "Checking candidate";
    if (t.phase=="result") return "Checking retained scene";
    if (t.phase=="apply") return "Preparing edit";
    if (t.phase=="verified" || t.phase=="checked") return "Finishing checks";
    return "Preparing review";
}

void launch(Session& session, bool enabled) {
    static int skill=0, mode=0;
    static float ground=0;
    ImGui::TextColored(blue,"Local selection");
    ImGui::SameLine();
    ImGui::TextDisabled("Offline  /  selected 3DGS layer");
    if (!enabled) {
        ImGui::TextWrapped("Choose Auto tools in AI Assistant to start a local task.");
        return;
    }
    ImGui::SetNextItemWidth(144);
    ImGui::Combo("##skill",&skill,"Depth\0Current selection\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(106);
    ImGui::Combo("##mode",&mode,"Preview\0Select\0Isolate\0");
    ImGui::SameLine();
    if (ImGui::Button("Start task",{-1,0}) && std::isfinite(ground)) {
        Json args={{"mode",modes[mode]}};
        if (!skill) args["ground_z"]=ground;
        auto command=std::string("/skill ")+(skill ? "current " : "depth ")+args.dump();
        session.transcript.push_back({"user",command});
        session.start({{"action","chat"},{"toolMode","auto"}});
    }
    if (!skill) {
        ImGui::SetNextItemWidth(100);
        ImGui::InputFloat("Ground Z",&ground,0.f,0.f,"%.3f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("World-space ground plane. Set this for your scene.");
    }
    ImGui::TextWrapped("%s",mode==0 ? "Preview restores the scene after review." :
        mode==1 ? "Select keeps the reviewed selection after approval." :
                  "Isolate asks before hiding the background. The source file is unchanged.");
}

void gallery(const SelectionTask& task) {
    if (task.stage!=selectedStage && task.running && task.state!="approval" && !task.paused)
        selectedStage=task.stage;
    const int count=task.mode=="isolate" ? 3 : 2;
    const float space=ImGui::GetStyle().ItemSpacing.x;
    const float tabWidth=(ImGui::GetContentRegionAvail().x-(count-1)*space)/count;
    const float width=(ImGui::GetContentRegionAvail().x-2*space)/3.f;
    for (int i=0;i<count;++i) {
        if (i) ImGui::SameLine();
        const auto n=task.stages[i].images.size();
        auto title=std::format("{}  {}/3",stages[i],n);
        if (i==selectedStage) ImGui::PushStyleColor(ImGuiCol_Button,accent);
        const bool clicked=ImGui::Button(title.c_str(),{tabWidth,0});
        if (i==selectedStage) ImGui::PopStyleColor();
        if (clicked && n) selectedStage=i;
    }
    const auto& stage=task.stages[selectedStage];
    if (cachedTask!=task.id || cachedStage!=selectedStage || cachedAttempt!=task.attempt) {
        releaseTaskImages();
        cachedTask=task.id;
        cachedStage=selectedStage;
        cachedAttempt=task.attempt;
    }
    if (!stage.metrics.empty()) {
        ImGui::Text("%s / %s Gaussians selected",countText(stage.selected).c_str(),countText(stage.live).c_str());
        if (selectedStage>0) {
            ImGui::SameLine();
            ImGui::TextColored(task.passed(selectedStage) ? green : amber,"%s",
                               task.passed(selectedStage) ? "Checks passed" : "Check failed");
        }
    }
    for (const auto& reason:stage.reasons) ImGui::TextWrapped("%s",reason.c_str());
    if (stage.images.empty()) return;
    selectedAngle=std::min(selectedAngle,int(stage.images.size())-1);
    for (int i=0;i<int(stage.images.size());++i) {
        if (i) ImGui::SameLine();
        auto& preview=cache[i];
        preview.load(stage.images[i]);
        ImGui::PushID(i);
        ImGui::BeginGroup();
        if (preview.texture) preview.draw(width,90);
        else ImGui::TextDisabled("No image");
        auto color=selectedAngle==i ? blue : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (i<int(stage.metrics.size()))
            ImGui::TextColored(color,"View %d   %.0f deg",i+1,stage.metrics[i].yaw*57.29578f);
        else ImGui::TextColored(color,"View %d",i+1);
        ImGui::EndGroup();
        if (ImGui::IsItemClicked()) selectedAngle=i;
        ImGui::PopID();
    }
    if (stage.selected && selectedAngle<int(stage.metrics.size())) {
        const auto& m=stage.metrics[selectedAngle];
        ImGui::Text("In frame %.1f%%   Coverage %.1f%%   Depth %.1f%%",
                    100*m.projected,100*m.coverage,100*m.depth);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
            "Projected centers, occupied grid cells and valid scene depth in the mask.\n"
            "These checks cannot identify the object. Inspect all three views.");
    }
    auto& preview=cache[selectedAngle];
    if (preview.texture) {
        preview.draw(ImGui::GetContentRegionAvail().x,320);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            auto size=ImGui::GetIO().DisplaySize;
            preview.draw(std::min(size.x*.65f,float(preview.width)),size.y*.65f);
            ImGui::EndTooltip();
        }
    }
}

void review(Session& session, bool toolsEnabled, const std::function<void()>& approval) {
    const auto& tasks=session.tasks();
    if (!session.busy()) {
        launch(session,toolsEnabled);
        if (!session.transcript.empty() && (session.transcript.back().role=="error" ||
                session.transcript.back().text.starts_with("Skill stopped.")))
            ImGui::TextWrapped("%s",session.transcript.back().text.c_str());
        ImGui::Separator();
    }
    const bool running=!tasks.empty() && tasks.front().running;
    if (session.busy() && !running) {
        ImGui::TextWrapped("%s",session.status.c_str());
        if (session.needsApproval()) approval();
        else if (ImGui::Button("Stop request")) session.cancel();
    }
    if (tasks.empty()) {
        ImGui::TextDisabled("No reviews yet");
        ImGui::TextWrapped("Start a local task or ask AI Assistant to review a selection. "
                           "Original, candidate and result views will appear here.");
        return;
    }
    if (latest!=tasks.front().id) {
        latest=tasks.front().id;
        selectedTask=selectedAngle=0;
        selectedStage=tasks.front().stage;
    }
    if (!running) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##history",label(tasks.at(selectedTask)).c_str())) {
            for (int i=0;i<int(tasks.size());++i)
                if (ImGui::Selectable(label(tasks[i]).c_str(),selectedTask==i)) {
                    selectedTask=i;
                    selectedStage=tasks[i].stage;
                    selectedAngle=0;
                }
            ImGui::EndCombo();
        }
    } else ImGui::TextColored(blue,"%s",label(tasks.front()).c_str());

    const auto& task=tasks.at(selectedTask);
    if (running) {
        ImGui::TextColored(task.paused || session.needsApproval() ? amber : green,"%s",phase(task));
        if (task.attempt) {
            ImGui::SameLine();
            ImGui::TextDisabled("Attempt %d",task.attempt);
        }
        if (session.canPause()) {
            if (ImGui::Button(task.paused ? "Resume" : "Pause")) session.setPaused(!task.paused);
            ImGui::SameLine();
        }
        if (session.canTakeSelection()) {
            if (ImGui::Button("Take over selection")) session.takeOver(true);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep only the checked selection. Preserve all background Gaussians.");
        } else if (!session.needsApproval()) {
            if (ImGui::Button("Take over")) session.takeOver();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop automation, discard temporary edits and restore the camera.");
            ImGui::SameLine();
            if (ImGui::Button("Stop")) session.cancel();
        }
    } else if (!session.busy() && task.editId) {
        if (ImGui::Button("Undo task")) session.undoTask(task.id);
        ImGui::SameLine();
        ImGui::TextDisabled("Only if this is still the latest edit");
    }
    if (!task.message.empty()) ImGui::TextWrapped("%s",task.message.c_str());
    const bool pending=running && session.needsApproval();
    if (pending && session.proposal().at("name")=="selection_skill") {
        approval();
        ImGui::Separator();
        ImGui::TextColored(blue,"Review steps");
        ImGui::TextWrapped("1. Capture three views of the original scene.");
        ImGui::TextWrapped("2. Check selection coverage and depth at each angle.");
        ImGui::TextWrapped("3. %s",task.mode=="preview" ? "Restore the scene and compare the candidate images." :
            task.mode=="select" ? "Ask before keeping the selection." :
            "Ask before hiding the background, then verify the retained scene.");
        return;
    }
    if (!running && task.stages[0].images.empty()) return;
    const float height=pending ? std::max(88.f,ImGui::GetContentRegionAvail().y-188.f) : 0.f;
    ImGui::BeginChild("##taskReview",{0,height},true);
    gallery(task);
    ImGui::EndChild();
    if (pending) approval();
}

// All file I/O and job control stay in the Python client. This panel submits
// the same local commands as chat, including every approval and undo guard.
void experiments(Session& session, bool enabled, const std::function<void()>& approval) {
    if (!enabled) {
        ImGui::TextWrapped("Choose Auto tools in AI Assistant to manage experiments.");
        return;
    }
    if (session.needsApproval()) {
        approval();
        return;
    }
    auto run=[&](std::string command) {
        if (session.busy()) return;
        session.transcript.push_back({"user",std::move(command)});
        session.start({{"action","chat"},{"toolMode","auto"}});
    };
    if (session.busy()) {
        ImGui::TextWrapped("%s",session.status.c_str());
        if (ImGui::Button("Stop request")) session.cancel();
        return;
    }
    if (ImGui::Button("Refresh experiments")) run("/lab list");
    ImGui::SameLine();
    ImGui::TextDisabled("Local workspace");
    if (session.status!="Ready") ImGui::TextWrapped("%s",session.status.c_str());
    if (!session.transcript.empty() && session.transcript.back().text.starts_with("Experiment stopped."))
        ImGui::TextWrapped("%s",session.transcript.back().text.c_str());
    if (session.labPanel.is_null()) {
        ImGui::TextWrapped("Refresh to load saved skills and recent jobs. Ask the assistant to propose a "
                           "Python experiment or use /lab in chat.");
        return;
    }
    ImGui::BeginChild("##experiments",{0,0},false);
    const auto& skills=session.labPanel.at("skills");
    if (!skills.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(blue,"Saved skills");
        ImGui::TextDisabled("Run on the selected layer with saved defaults");
        for (const auto& item:skills) {
            auto name=item.at("name").get<std::string>();
            ImGui::PushID(name.c_str());
            if (ImGui::Button("Run skill"))
                run("/skill "+name+" "+Json{{"version",item.at("version")}}.dump());
            ImGui::SameLine();
            ImGui::Text("%s   v%d",name.c_str(),item.at("version").get<int>());
            ImGui::TextWrapped("%s",item.at("description").get_ref<const std::string&>().c_str());
            ImGui::PopID();
        }
    }
    ImGui::Spacing();
    ImGui::TextColored(blue,"Recent experiments");
    auto& jobs=session.labPanel.at("jobs");
    if (jobs.empty()) ImGui::TextDisabled("No experiments yet");
    for (const auto& row:jobs) {
        const auto id=row.at("id").get<std::string>();
        const auto status=row.at("status").get<std::string>();
        const auto review=row.at("review").get<std::string>();
        const auto kind=row.at("kind").get<std::string>();
        ImGui::PushID(id.c_str());
        ImGui::Separator();
        ImGui::TextColored(status=="succeeded" ? green : amber,"%s  /  %s",
                           row.at("title").get_ref<const std::string&>().c_str(),
                           review.empty() ? status.c_str() : review.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s  %.8s",row.at("device").get_ref<const std::string&>().c_str(),id.c_str());
        auto info=row.at("info").get<std::string>();
        if (!info.empty()) ImGui::TextWrapped("%s",info.c_str());
        if (row.at("checkpoint").get<bool>()) ImGui::TextDisabled("Checkpoint available");
        auto action=[&](const char* label,const char* op) {
            ImGui::SameLine();
            if (ImGui::Button(label)) run(std::string("/lab ")+op+" "+Json{{"job",id}}.dump());
        };
        const float progress=row.at("progress").get<float>();
        if (progress>=0) ImGui::ProgressBar(progress,{-1,0});
        if (ImGui::Button("Copy ID")) ImGui::SetClipboardText(id.c_str());
        if (status=="queued" || status=="running") action("Cancel","cancel");
        else if (status=="cancelled" || status=="timed_out" || status=="failed" || status=="interrupted")
            action("Resume","resume");
        else if (status=="succeeded" && kind!="analysis") {
            if (review=="pending") {
                action("Accept","accept");
                action("Discard","discard");
            } else if (review=="accepted") action("Undo","undo");
            else if (review!="unchanged") action("Preview","preview");
        }
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::EndChild();
}
} // namespace

void releaseTaskImages() {
    for (auto& p:cache) {
        if (p.texture) glDeleteTextures(1,&p.texture);
        p={};
    }
    cachedTask=0;
}

void drawTasks(bool& open, Session& session, const splat_editor::EditorApi& api,
               bool toolsEnabled, const std::function<void()>& approval) {
    const auto screen=ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({16,90},ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize({510,std::clamp(screen.y-120,440.f,760.f)},ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints({432,420},{1800,1800});
    if (ImGui::Begin("Task Manager",&open,ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::BeginTabBar("##taskTabs")) {
            const bool incoming=!session.tasks().empty() && latest!=session.tasks().front().id;
            if (ImGui::BeginTabItem("Selection reviews",nullptr,incoming ? ImGuiTabItemFlags_SetSelected : 0)) {
                review(session,toolsEnabled,approval);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Background jobs")) {
                ImGui::TextWrapped("Follow editor jobs and cancel supported operations.");
                ImGui::SetNextItemOpen(true,ImGuiCond_Once);
                splat_editor::drawEditorJobs(api);
                ImGui::EndTabItem();
            }
            const auto lab=std::getenv("SPLATSHOP_LAB");
            if (lab && std::string_view(lab)=="1" && ImGui::BeginTabItem("Experiments")) {
                experiments(session,toolsEnabled,approval);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}
} // namespace assistant
