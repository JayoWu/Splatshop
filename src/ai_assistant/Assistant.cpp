#include "Assistant.h"
#include "Session.h"
#include "mcp/Tools.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>

namespace assistant {
namespace {
enum Provider { Codex, OpenAI, Custom };
constexpr const char* names[] = {"Codex", "OpenAI", "Custom"};
constexpr const char* ids[] = {"codex", "openai", "custom"};
const ImVec4 blue{0.42f,0.78f,1.f,1.f}, green{0.44f,0.88f,0.72f,1.f}, amber{1.f,0.75f,0.44f,1.f};
std::unique_ptr<Session> session;
ImFont* font = nullptr;
bool open = false, drawn = false;
int provider = Codex, protocol = 0;
char model[3][192] = {"", "gpt-4.1-mini", ""};
char keys[3][512]{};
char base[1024] = "http://127.0.0.1:11434/v1";
char prompt[8192]{};
size_t displayed = 0;

void clearKey(int index) {
    volatile char* p = keys[index];
    for (size_t i = 0; i < sizeof(keys[index]); ++i) p[i] = 0;
}

void clearConnection() {
    session->transcript.clear();
    session->models.clear();
    session->status.clear();
    prompt[0] = 0;
    displayed = 0;
}

void start(const char* action) {
    Json data = {{"provider",ids[provider]}, {"action",action}, {"model",model[provider]}};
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
    ImGui::InputTextWithHint("##model",provider == Codex ? "Default Codex model" : "Enter model ID",
                             model[provider],sizeof(model[provider]));
    if (!session->models.empty()) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##models","Pick")) {
            for (const auto& m : session->models) {
                if (ImGui::Selectable(m.c_str(),m == model[provider]))
                    std::snprintf(model[provider],sizeof(model[provider]),"%s",m.c_str());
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

void chat() {
    float reserved = session->needsApproval() ? 210.f : session->busy() ? 44.f : 120.f;
    float height = std::max(70.f, ImGui::GetContentRegionAvail().y - reserved);
    ImGui::BeginChild("##conversation",{0,height},true);
    if (session->transcript.empty()) {
        ImGui::TextColored(blue,"Ask about your scene");
        ImGui::TextWrapped("Read-only tools can send scene details to the selected provider. Changes and viewport images require approval.");
        ImGui::Spacing();
        ImGui::TextDisabled("Try a prompt");
        if (!session->busy()) {
            if (ImGui::Button("Inspect scene")) std::snprintf(prompt,sizeof(prompt),"List the loaded layers and their counts.");
            ImGui::SameLine();
            if (ImGui::Button("Frame selection")) std::snprintf(prompt,sizeof(prompt),"Frame the selected layer with the camera.");
        }
    }
    for (const auto& line : session->transcript) {
        bool user = line.role == "user";
        if (line.role == "tool") {
            ImGui::TextColored(line.text.ends_with("failed") ? amber : green,"MCP   %s",line.text.c_str());
        } else {
            ImGui::TextColored(user ? blue : line.role == "error" ? amber : green,
                               "%s",user ? "You" : line.role == "error" ? "Connection" : "Assistant");
            ImGui::TextWrapped("%s",line.text.c_str());
        }
        ImGui::Spacing();
    }
    if (displayed != session->transcript.size()) {
        ImGui::SetScrollHereY(1.f);
        displayed = session->transcript.size();
    }
    ImGui::EndChild();
}

void actions() {
    if (session->needsApproval()) {
        const auto& proposal = session->proposal();
        auto name = proposal.at("name").get<std::string>();
        bool capture = isImageCapture(proposal.at("name"));
        ImGui::TextColored(amber,"%s",capture ? (name=="depth_capture" ? "Share depth image?" : "Share viewport image?") : "Apply editor operation?");
        ImGui::BeginChild("##details",{0,100},true);
        ImGui::TextWrapped("%s   /   %s",name.c_str(),provider == Custom ? base : names[provider]);
        ImGui::TextWrapped("%s",proposal.at("arguments").dump().c_str());
        ImGui::EndChild();
        if (ImGui::Button("Allow once")) session->decide(true);
        ImGui::SameLine();
        if (ImGui::Button("Reject")) session->decide(false);
        ImGui::SameLine();
    }
    if (session->busy()) {
        if (ImGui::Button("Stop")) session->cancel();
        return;
    }
    bool submit = ImGui::InputTextMultiline("##prompt",prompt,sizeof(prompt),{-1,64},
                                             ImGuiInputTextFlags_EnterReturnsTrue);
    if ((ImGui::Button("Send",{90,0}) || submit) && std::string_view(prompt).find_first_not_of(" \t\r\n") != std::string_view::npos) {
        session->transcript.push_back({"user",prompt});
        prompt[0] = 0;
        start("chat");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Ctrl+Enter to send");
    ImGui::SameLine();
    if (ImGui::Button("Clear") && !session->busy()) {
        session->transcript.clear();
        displayed = 0;
        prompt[0] = 0;
    }
}
} // namespace

void setup(SplatEditor& editor) {
    session = std::make_unique<Session>(splat_mcp::editorTools(&editor));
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
void toggle() {
    open = !open;
    if (!open && session->busy()) session->cancel();
}

void panel() {
    if (!open || session->hideForCapture()) return;
    drawn = true;
    auto screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({std::max(12.f,screen.x - 466),128},ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize({448,std::clamp(screen.y - 156,475.f,660.f)},ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints({360,360},{2000,2000});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{14,12});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{8,5});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{8,7});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,4.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,{0.065f,0.083f,0.108f,0.99f});
    ImGui::PushStyleColor(ImGuiCol_ChildBg,{0.042f,0.054f,0.073f,1.f});
    if (font) ImGui::PushFont(font);
    if (ImGui::Begin("AI Assistant",&open,ImGuiWindowFlags_NoCollapse)) {
        if (!session->busy()) settings();
        else ImGui::TextColored(blue,"%s   /   %s",names[provider],model[provider][0] ? model[provider] : "Default");
        if (!session->status.empty()) {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextColored(session->busy() ? amber : blue,"%s",session->status.c_str());
            ImGui::PopTextWrapPos();
        }
        chat();
        actions();
    }
    ImGui::End();
    if (font) ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    if (!open && session->busy()) session->cancel();
}

void poll() {
    // Skip the approval frame. Capture only after a full frame without this panel.
    if (!(drawn && session->hideForCapture())) {
        auto count = session->models.size();
        session->poll();
        if (count == 0 && !session->models.empty() && !model[provider][0])
            std::snprintf(model[provider],sizeof(model[provider]),"%s",session->models.front().c_str());
    }
    drawn = false;
}
void shutdown() {
    session.reset();
    for (int i = 0; i < 3; ++i) clearKey(i);
}
} // namespace assistant
