// Exercise the production panel in a hidden GL context. Input goes only to
// this test's ImGuiIO. The fixture forwards editor calls to the Truck scene.
#include "editor_fixture.h"
#include "ai_assistant/Assistant.h"
#include "GL/glew.h"
#include "GLFW/glfw3.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"
#include "stb/stb_image_write.h"
#include <chrono>
#include <filesystem>
#include <set>

namespace {
constexpr int width=548, height=900;
std::map<ImGuiID,ImRect> bounds;
std::map<ImGuiID,std::string> labels;
std::map<std::string,ImVec2> buttons;
std::set<ImTextureID> images;

void frame() {
    bounds.clear();
    labels.clear();
    buttons.clear();
    images.clear();
    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
    assistant::panel();
    ImGui::Render();
    // Tabs report labels before their bounds. Buttons report them afterwards.
    for (const auto& [id,label]:labels)
        if (bounds.contains(id)) buttons[label]=bounds.at(id).GetCenter();
    glClearColor(.03f,.04f,.06f,1);
    glClear(GL_COLOR_BUFFER_BIT);
    auto* data=ImGui::GetDrawData();
    ImGui_ImplOpenGL3_RenderDrawData(data);
    for (int i=0;i<data->CmdListsCount;++i)
        for (const auto& cmd:data->CmdLists[i]->CmdBuffer)
            if (cmd.TextureId && cmd.TextureId!=ImGui::GetIO().Fonts->TexID)
                images.insert(cmd.TextureId);
    if (glGetError()!=GL_NO_ERROR) throw std::runtime_error("OpenGL panel rendering failed.");
}

void click(const std::string& label) {
    if (!buttons.contains(label)) throw std::runtime_error("Missing control "+label);
    auto& io=ImGui::GetIO();
    io.MousePos=buttons.at(label);
    io.MouseDown[0]=true;
    frame();
    io.MouseDown[0]=false;
    frame();
    io.MousePos={-1,-1};
    frame();
}

void capture(const char* name) {
    auto* dir=std::getenv("SPLATSHOP_SKILL_RESULTS");
    if (!dir) return;
    const auto path=std::filesystem::path(dir)/name;
    std::vector<unsigned char> pixels(width*height*3);
    glReadPixels(0,0,width,height,GL_RGB,GL_UNSIGNED_BYTE,pixels.data());
    stbi_flip_vertically_on_write(true);
    if (!stbi_write_jpg(path.string().c_str(),width,height,3,pixels.data(),95))
        throw std::runtime_error("Unable to save test image.");
}
} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext*,const ImRect& box,ImGuiID id) { bounds[id]=box; }
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*,ImGuiID id,const char* label,ImGuiItemStatusFlags) {
    if (label) labels[id]=label;
}
void ImGuiTestEngineHook_IdInfo(ImGuiContext*,ImGuiDataType,ImGuiID,const void*) {}
void ImGuiTestEngineHook_IdInfo(ImGuiContext*,ImGuiDataType,ImGuiID,const void*,const void*) {}
void ImGuiTestEngineHook_Log(ImGuiContext*,const char*,...) {}

int main() try {
    splat_editor::EditorApi api;
    auto fixture=receive();
    registerFixture(api,fixture);
    const bool lab=fixture.at("commands").at(0)=="experiments";
    if (!glfwInit()) throw std::runtime_error("GLFW unavailable.");
    glfwWindowHint(GLFW_VISIBLE,GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,5);
    auto* window=glfwCreateWindow(width,height,"Task panel fixture",nullptr,nullptr);
    if (!window) throw std::runtime_error("GL context unavailable.");
    glfwMakeContextCurrent(window);
    if (glewInit()!=GLEW_OK) throw std::runtime_error("GLEW unavailable.");
    glGetError();
    auto* ctx=ImGui::CreateContext();
    ctx->TestEngineHookItems=true;
    ctx->IO.IniFilename=nullptr;
    ctx->IO.DisplaySize={width,height};
    ctx->IO.Fonts->AddFontDefault();
    ImGui_ImplOpenGL3_Init("#version 450");
    assistant::setup(api);
    assistant::toggleTasks();
    frame();
    frame();
    bool resumed=false;
    if (lab) {
        auto waitFor=[](const char* label) {
            auto end=std::chrono::steady_clock::now()+std::chrono::seconds(12);
            while (!buttons.contains(label)) {
                if (std::chrono::steady_clock::now()>end)
                    throw std::runtime_error(std::string("Missing experiment action: ")+label);
                assistant::poll();
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        click("Experiments");
        click("Refresh experiments");
        waitFor("Run skill");
        if (!buttons.contains("Undo")) throw std::runtime_error("Reviewed experiment missing");
        capture("lab-panel.jpg");
        click("Undo");
        waitFor("Reject");
        click("Reject");
        waitFor("Refresh experiments");
    } else {
        click("Start task");

        bool approved=false;
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        while (!buttons.contains("Start task")) {
            if (std::chrono::steady_clock::now()>deadline) throw std::runtime_error("Panel timeout.");
            assistant::poll();
            frame();
            if (!approved && buttons.contains("Allow once")) {
                capture("panel-approval.jpg");
                click("Allow once");
                approved=true;
            } else if (!resumed && buttons.contains("Pause")) {
                click("Pause");
                assistant::poll();
                frame();
                click("Resume");
                resumed=true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        frame();
        capture("panel-candidate.jpg");
        if (!resumed || !approved || images.size()!=3 || !buttons.contains("Candidate  3/3"))
            throw std::runtime_error("Incomplete task panel preview.");
        click("Original  3/3");
        if (images.size()!=3) throw std::runtime_error("Original images missing.");
        capture("panel-original.jpg");
    }
    assistant::shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    Json result=lab ? Json{{"panel","experiments"}} :
        Json{{"panel","preview"},{"images",images.size()},{"resumed",resumed}};
    std::cout << result.dump() << std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
