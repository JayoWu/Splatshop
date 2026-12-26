#include "Assistant.h"
#include "Prompt.h"
#include "Session.h"
#include "TaskPanel.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>

namespace assistant {
namespace {
enum Provider { Codex, OpenAI, Custom };
constexpr const char* names[] = {"Codex", "OpenAI", "Custom"};
constexpr const char* ids[] = {"codex", "openai", "custom"};
const ImVec4 blue{0.42f,0.78f,1.f,1.f}, green{0.44f,0.88f,0.72f,1.f}, amber{1.f,0.75f,0.44f,1.f};
std::unique_ptr<Session> session;
const splat_editor::EditorApi* editorApi=nullptr;
ImFont* font = nullptr;
bool open = false, tasksOpen = false, drawn = false;
int provider = Codex, protocol = 0;
char model[3][192] = {"", "gpt-4.1-mini", ""};
char keys[3][512]{};
char base[1024] = "http://127.0.0.1:11434/v1";
char prompt[8192]{};
constexpr const char* toolModes[] = {"auto", "chat", "all"};
int toolMode = 0;
bool focusPrompt = false, showSettings = true;
size_t displayed = 0, displayedBytes = 0;

void clearKey(int index) {
    volatile char* p = keys[index];
    for (size_t i = 0; i < sizeof(keys[index]); ++i) p[i] = 0;
}

void clearConnection() {
    session->clear();
    session->models.clear();
    displayed = 0;
}

void start(const char* action) {
    Json data = {{"provider",ids[provider]}, {"action",action}, {"model",model[provider]}};
    data["toolMode"] = toolModes[toolMode];
    if (provider != Codex) data["key"] = keys[provider];
    if (provider == Custom) {
        data["base"] = base;
        data["protocol"] = protocol ? "responses" : "chat";
    }
    session->start(std::move(data));
}

void settings() {
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##provider", &provider, "Codex  /  ChatGPT\0OpenAI  /  API key\0Custom  /  Base URL\0"))
        clearConnection();
    ImGui::PushID(provider);
    if (provider == Custom) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##url","https://server.example/v1",base,sizeof(base))) {
            clearKey(Custom);
            clearConnection();
        }
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Combo("##protocol",&protocol,"Chat Completions\0Responses API\0")) clearConnection();
    }
    if (provider != Codex) {
        ImGui::SetNextItemWidth(-72);
        if (ImGui::InputTextWithHint("##key",provider == Custom ? "API key (optional)" : "API key or OPENAI_API_KEY",
                keys[provider],sizeof(keys[provider]),ImGuiInputTextFlags_Password | ImGuiInputTextFlags_NoUndoRedo))
            clearConnection();
        ImGui::SameLine();
        if (ImGui::Button("Forget",{-1,0})) {
            clearKey(provider);
            clearConnection();
        }
    }
    ImGui::SetNextItemWidth(session->models.empty() ? -1.f : -86.f);
    if (ImGui::InputTextWithHint("##model",provider == Codex ? "Default Codex model" : "Enter model ID",
                                 model[provider],sizeof(model[provider])))
        session->disconnect();
    if (!session->models.empty()) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##models","Pick")) {
            for (const auto& m : session->models) {
                if (ImGui::Selectable(m.c_str(),m == model[provider])) {
                    session->disconnect();
                    std::snprintf(model[provider],sizeof(model[provider]),"%s",m.c_str());
                }
            }
            ImGui::EndCombo();
        }
    }
    if (provider == Codex) {
        if (ImGui::Button("Sign in with ChatGPT")) start("login");
        ImGui::SameLine();
    }
    if (ImGui::Button("Load models")) start("connect");
    if (!session->models.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%d models",int(session->models.size()));
    }
    ImGui::PopID();
}

constexpr float inputHeight = 64.f;

void chat() {
    float reserved = session->needsApproval() ? 200.f :
        inputHeight + ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 10.f;
    float height = std::max(70.f, ImGui::GetContentRegionAvail().y - reserved);
    ImGui::BeginChild("##conversation",{0,height},true);
    const bool following = ImGui::GetScrollMaxY() - ImGui::GetScrollY() <= ImGui::GetTextLineHeightWithSpacing();
    if (session->transcript.empty()) {
        const bool chatOnly = toolMode == 1;
        ImGui::TextColored(blue,"%s",chatOnly ? "Chat only" : "Ask about your scene");
        ImGui::TextWrapped("%s",chatOnly ? "Editor tools are off. Previous messages are still included." :
            "Use a vision model or type /skills for local workflows. Image access and edits require approval.");
        ImGui::Spacing();
        ImGui::TextDisabled("Try a prompt");
        if (!session->busy()) {
            auto example = [](const char* label, const char* text) {
                if (ImGui::Button(label)) {
                    std::snprintf(prompt,sizeof(prompt),"%s",text);
                    focusPrompt = true;
                }
            };
            if (chatOnly) example("Explain Mesh Proxy","What does Mesh Proxy do?");
            else {
                example("Inspect scene","List the loaded layers and their counts.");
                ImGui::SameLine();
                example("Frame selection","Frame the selected layer with the camera.");
                example("Look at view","Inspect the current viewport image and describe the visible objects. Do not edit.");
                ImGui::SameLine();
                example("Preview object","Preview a selection of the main visible object using the viewport image. Stop before applying.");
                example("Local skills","/skills");
                ImGui::SameLine();
                example("Review selection","/skill current");
                const auto lab = std::getenv("SPLATSHOP_LAB");
                if (lab && std::string_view(lab)=="1") {
                    example("Experiments","/lab list");
                    ImGui::SameLine();
                    example("Lab commands","/lab");
                }
            }
        }
    }
    for (const auto& line : session->transcript) {
        bool user = line.role == "user";
        if (line.role == "tool") {
            ImGui::TextColored(line.text.ends_with("failed") ? amber : green,"Editor   %s",line.text.c_str());
        } else {
            bool partial = line.role == "partial";
            ImGui::TextColored(user ? blue : (line.role == "error" || partial) ? amber : green,
                               "%s",user ? "You" : partial ? "Assistant (incomplete)" :
                               line.role == "error" ? "Connection" : "Assistant");
            ImGui::TextWrapped("%s",line.text.c_str());
        }
        ImGui::Spacing();
    }
    if (!session->streaming.empty()) {
        ImGui::TextColored(green,"Assistant");
        ImGui::TextWrapped("%s",session->streaming.c_str());
    }
    if (displayed != session->transcript.size() || displayedBytes != session->streaming.size()) {
        if (following || (!session->transcript.empty() && session->transcript.back().role == "user"
                          && displayed != session->transcript.size()))
            ImGui::SetScrollHereY(1.f);
        displayed = session->transcript.size();
        displayedBytes = session->streaming.size();
    }
    ImGui::EndChild();
}

void actions() {
    if (session->needsApproval()) {
        const auto& proposal = session->proposal();
        auto name = proposal.at("name").get<std::string>();
        bool capture = isImageCapture(proposal.at("name"));
        bool keep = name == "selection_keep";
        const auto& args=proposal.at("arguments");
        bool batch=name=="editor_transaction";
        bool skill=name=="selection_skill";
        bool experiment=name=="local_experiment";
        if (experiment)
            ImGui::TextWrapped("Review the experiment. Approved Python runs with your permissions and can "
                               "continue after the chat closes.");
        else if (skill)
            ImGui::TextColored(amber,"Allow a temporary multi-view selection review?");
        else if (name=="transaction_finish")
            ImGui::TextColored(amber,"%s this preview?",args.value("action","")=="discard" ? "Discard" : "Keep");
        else if (proposal.value("temporaryCamera",false))
            ImGui::TextColored(amber,"Orbit for a second view, then restore the camera?");
        else if (batch)
            ImGui::TextColored(amber,"Apply all %d edits as one undo step?",int(args.at("commands").size()));
        else
            ImGui::TextColored(amber,"%s",capture ? (name=="depth_capture" ? "Share depth image?" : "Share viewport image?") :
                               keep ? "Keep selection and remove the rest?" :
                               name=="job_start" ? "Start a background job?" : "Apply editor operation?");
        ImGui::BeginChild("##details",{0,100},true,experiment ? ImGuiWindowFlags_HorizontalScrollbar : 0);
        const bool local=skill && !args.value("shareImages",true);
        ImGui::TextWrapped("%s   /   %s",name.c_str(),local ? "Local only" :
                           (provider == Custom ? base : names[provider]));
        if (skill) {
            ImGui::TextWrapped("%s on layer %d (%s). Orbit and restore, capture up to 12 RGB/depth pairs, "
                "try temporary boxes. Permanent edits require a separate approval.",
                args.at("skill").get_ref<const std::string&>().c_str(),args.at("id").get<int>(),
                args.at("mode").get_ref<const std::string&>().c_str());
            if (!local) ImGui::TextWrapped("Share the three candidate views with this model.");
        }
        if (keep && args.is_object() && args.contains("expectedLive") && args.at("expectedLive").is_number_unsigned()
                && args.contains("expectedSelected") && args.at("expectedSelected").is_number_unsigned()) {
            auto live=args.at("expectedLive").get<unsigned long long>();
            auto selected=args.at("expectedSelected").get<unsigned long long>();
            if (live > selected) ImGui::TextWrapped("Keep %llu, soft-delete %llu. Undo with Ctrl+Z.",selected,live-selected);
        }
        if (batch) {
            const auto& last=args.at("commands").back();
            if (last.at("name")=="selection_keep") {
                const auto& k=last.at("arguments");
                if (k.contains("expectedLive") && k.contains("expectedSelected")) {
                    auto count=k.at("expectedSelected").get<long long>();
                    ImGui::TextWrapped("Keep %lld, soft-delete %lld. Undo with Ctrl+Z.",count,
                                      k.at("expectedLive").get<long long>()-count);
                }
            }
            int index=0;
            for (const auto& op:args.at("commands"))
                ImGui::TextWrapped("%d. %s  %s",++index,op.at("name").get_ref<const std::string&>().c_str(),
                                   op.at("arguments").dump().c_str());
        } else if (experiment) {
            auto detail=args;
            detail.erase("code");
            ImGui::TextWrapped("%s",detail.dump(2).c_str());
            if (args.contains("code")) ImGui::TextUnformatted(args.at("code").get_ref<const std::string&>().c_str());
        } else if (!skill) ImGui::TextWrapped("%s",args.dump().c_str());
        ImGui::EndChild();
        if (ImGui::Button("Allow once")) session->decide(true);
        ImGui::SameLine();
        if (ImGui::Button("Reject")) session->decide(false);
        ImGui::SameLine();
        if (ImGui::Button("Stop")) session->cancel();
        return;
    }
    if (focusPrompt) {
        ImGui::SetKeyboardFocusHere();
        focusPrompt = false;
    }
    bool submit = promptInput(prompt,sizeof(prompt),inputHeight,session->busy());
    if (session->busy()) {
        if (ImGui::Button("Stop",{76,0})) session->cancel();
        ImGui::SameLine();
        ImGui::TextDisabled("Draft your next message");
        return;
    }
    if ((ImGui::Button("Send",{76,0}) || submit) && hasMessage(prompt)) {
        session->transcript.push_back({"user",prompt});
        prompt[0] = 0;
        showSettings = false;
        focusPrompt = true;
        start("chat");
        return;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(132);
    if (ImGui::Combo("##tools",&toolMode,"Auto tools\0Chat only\0All tools\0"))
        session->disconnect();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Auto loads relevant tools on demand.\nChat only disables editor access.\nAll sends every tool definition.");
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        session->clear();
        displayed = 0;
        prompt[0] = 0;
        focusPrompt = true;
    }
    ImGui::TextDisabled("Enter to send   /   Shift+Enter for a new line");
}
} // namespace

void setup(const splat_editor::EditorApi& api) {
    editorApi=&api;
    session = std::make_unique<Session>(api);
    const char* file = std::getenv("SPLATSHOP_FONT");
    if (!file) file = "C:/Windows/Fonts/msyh.ttc";
    std::error_code ec;
    if (std::filesystem::is_regular_file(file,ec)) {
        ImFontConfig cfg;
        cfg.OversampleH = cfg.OversampleV = 1;
        auto atlas = ImGui::GetIO().Fonts;
        font = atlas->AddFontFromFileTTF(file,16,&cfg,atlas->GetGlyphRangesChineseFull());
    }
}

bool visible() { return open; }
bool tasksVisible() { return tasksOpen; }
void toggleTasks() {
    tasksOpen=!tasksOpen;
    if (!tasksOpen && !open) session->disconnect();
}
void toggle() {
    open = !open;
    focusPrompt = open;
    if (!open && !tasksOpen) session->disconnect();
}

void panel() {
    if (!tasksOpen || session->tasks().empty()) releaseTaskImages();
    if ((!open && !tasksOpen) || session->hideForCapture()) return;
    drawn = true;
    auto screen = ImGui::GetIO().DisplaySize;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{14,12});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{8,5});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{8,7});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,4.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,{0.065f,0.083f,0.108f,0.99f});
    ImGui::PushStyleColor(ImGuiCol_ChildBg,{0.042f,0.054f,0.073f,1.f});
    if (font) ImGui::PushFont(font);
    bool approvalDrawn=false;
    if (tasksOpen) drawTasks(tasksOpen,*session,*editorApi,toolMode!=1,[&] {
        actions();
        approvalDrawn=true;
    });
    if (open) {
        ImGui::SetNextWindowPos({std::max(12.f,screen.x - 466),128},ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize({448,std::clamp(screen.y - 156,475.f,660.f)},ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints({360,360},{2000,2000});
        if (ImGui::Begin("AI Assistant",&open,ImGuiWindowFlags_NoCollapse)) {
            if (!session->busy()) {
                if (ImGui::Button(showSettings ? "Hide settings" : "Settings")) showSettings = !showSettings;
                ImGui::SameLine();
            }
            ImGui::TextColored(blue,"%s   /   %s",names[provider],model[provider][0] ? model[provider] : "Default");
            if (showSettings && !session->busy()) settings();
            if (!session->status.empty()) {
                ImGui::PushTextWrapPos(0.f);
                ImGui::TextColored(session->busy() ? amber : blue,"%s",session->status.c_str());
                ImGui::PopTextWrapPos();
            }
            chat();
            if (approvalDrawn && session->needsApproval()) ImGui::TextColored(amber,"Review this request in Tasks.");
            else actions();
        }
        ImGui::End();
    }
    if (font) ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    if (!open && !tasksOpen) session->disconnect();
}

void poll() {
    // Skip the approval frame. Capture only after a full frame without this panel.
    if (!(drawn && session->hideForCapture())) {
        auto count = session->models.size();
        int lastTask=session->tasks().empty() ? 0 : session->tasks().front().id;
        session->poll();
        if (!session->tasks().empty() && lastTask!=session->tasks().front().id) tasksOpen=true;
        if (count == 0 && !session->models.empty() && !model[provider][0])
            std::snprintf(model[provider],sizeof(model[provider]),"%s",session->models.front().c_str());
    }
    drawn = false;
}
void shutdown() {
    if (session) session->disconnect();
    releaseTaskImages();
    editorApi=nullptr;
    session.reset();
    for (int i = 0; i < 3; ++i) clearKey(i);
}
} // namespace assistant
