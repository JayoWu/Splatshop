#include "camera_studio/CameraStudio.h"
#include "camera_studio/CameraPathIO.h"
#include "camera_studio/CameraStudioHost.h"
#include "imgui.h"
#include "ImGuizmo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

void check(bool condition, const std::string& message) {
    if(!condition) throw std::runtime_error(message);
}

struct HostCalls {
    size_t total = 0, prepare = 0, samples = 0, restore = 0, shutdown = 0, render = 0, destroyed = 0;
    std::vector<std::string> events;
    CameraPreviewRequest lastPreview;
    CameraKeyframe camera;
    std::uintptr_t texture = 0xCAFE;
    void record(const char* event) { ++total; events.emplace_back(event); }
};

class MockCameraStudioHost final : public CameraStudioHost {
    std::shared_ptr<HostCalls> calls;
public:
    explicit MockCameraStudioHost(std::shared_ptr<HostCalls> state) : calls(std::move(state)) {
        calls->camera.position = {3, 4, 5};
        calls->camera.fovy = 55;
    }
    ~MockCameraStudioHost() override { ++calls->destroyed; }
    CameraKeyframe camera() const override { calls->record("camera"); return calls->camera; }
    void applyCamera(const CameraKeyframe& camera) override { calls->record("apply"); calls->camera = camera; }
    CameraStudioViewport viewport() const override {
        calls->record("viewport");
        return {glm::mat4(1), glm::mat4(1), {1440, 900}};
    }
    CameraStudioInput input() const override { calls->record("input"); return {}; }
    glm::vec3 overviewTarget() const override { calls->record("target"); return {0, 0, 0}; }
    float overviewRadius() const override { calls->record("radius"); return 4; }
    void captureOverview() override { calls->record("capture"); }
    void restoreOverview() override { calls->record("restore"); ++calls->restore; }
    void consumeMouse() override { calls->record("consumeMouse"); }
    void prepareStudio() override { calls->record("prepare"); ++calls->prepare; }
    CameraStudioAvailability availability() const override { calls->record("availability"); return {}; }
    void disableShortcuts() override { calls->record("disableShortcuts"); }
    void cancelAction() override { calls->record("cancelAction"); }
    std::vector<glm::vec3> sampleScenePoints() override {
        calls->record("sample"); ++calls->samples;
        return {{-.2f, -.2f, 0}, {.2f, .2f, 0}};
    }
    CameraPreviewFrame renderPreview(const CameraPreviewRequest& request) override {
        calls->record("render"); ++calls->render; calls->lastPreview = request;
        check(request.width >= 16 && request.height >= 16, "Preview request has valid dimensions");
        check(!request.readback, "Interactive preview does not request CPU video readback");
        return {calls->texture, {}};
    }
    void shutdown() override { calls->record("shutdown"); ++calls->shutdown; }
};

struct ImGuiContextScope {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGuiContextScope() {
        ImGui::SetCurrentContext(context);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = {1440, 900};
        io.DeltaTime = 1.0f / 60;
        // 此版本的 Build 不会为无后端 context 自动补字体。
        check(io.Fonts->AddFontDefault() != nullptr, "Add default font for the headless ImGui context");
        check(io.Fonts->Build(), "Build ImGui fonts without a platform/render backend");
        check(io.Fonts->Fonts.Size > 0 && io.Fonts->Fonts[0]->IsLoaded(), "Headless font atlas is usable");
        io.Fonts->SetTexID((ImTextureID)(intptr_t)1);
    }
    ~ImGuiContextScope() {
        ImGui::DestroyContext(context);
        ImGui::SetCurrentContext(previous);
    }
};

bool drawFrame(CameraStudio& studio, std::uintptr_t expectedTexture = 0) {
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();
    studio.drawGui();
    ImGui::Render();
    if(!expectedTexture) return false;
    const auto* data = ImGui::GetDrawData();
    if(!data) return false;
    for(int list = 0; list < data->CmdListsCount; ++list)
        for(const auto& command : data->CmdLists[list]->CmdBuffer)
            if((std::uintptr_t)command.TextureId == expectedTexture && command.ElemCount > 0) return true;
    return false;
}

void testCloseAndReopen() {
    const auto calls = std::make_shared<HostCalls>();
    {
        CameraStudio studio(std::make_unique<MockCameraStudioHost>(calls));
        check(!studio.isOpen(), "New studio is closed");
        studio.open();
        check(studio.isOpen() && calls->prepare == 1 && calls->samples == 1,
              "Open prepares the host and samples the scene");
        const auto prepared = std::find(calls->events.begin(), calls->events.end(), "prepare");
        const auto sampled = std::find(calls->events.begin(), calls->events.end(), "sample");
        check(prepared < sampled, "Host is prepared before scene sampling");
        const auto restores = calls->restore;
        studio.close();
        check(!studio.isOpen() && calls->restore == restores + 1, "Close restores the overview camera");
        check(calls->shutdown == 0, "Close preserves host resource cache");
        studio.open();
        check(studio.isOpen() && calls->prepare == 2 && calls->samples == 2, "Close permits reopening");
        studio.shutdown();
        check(!studio.isOpen() && calls->shutdown == 1, "Explicit shutdown closes and releases host resources once");
        check(calls->events.size() >= 2 && calls->events[calls->events.size()-2] == "restore" &&
              calls->events.back() == "shutdown", "Overview restores before resources are released");
        const auto afterShutdown = calls->total;
        studio.shutdown();
        studio.close();
        studio.open();
        studio.update(.1f);
        studio.render();
        check(!studio.handleDesktopInput(), "A shut-down studio never consumes input");
        studio.drawGui();
        check(!studio.isOpen() && calls->total == afterShutdown,
              "Every public entry point is inert after shutdown, even without an ImGui context");
    }
    check(calls->shutdown == 1 && calls->destroyed == 1, "Destruction does not repeat explicit shutdown");
}

void testKeyframeControl() {
    auto calls=std::make_shared<HostCalls>();
    CameraStudio studio(std::make_unique<MockCameraStudioHost>(calls));
    studio.open();
    studio.addCurrentCamera();
    calls->camera.position.x+=2;
    studio.addCurrentCamera();
    const auto original=studio.document();
    auto key=original.path.keys[0];
    key.secondsToNext=1.5f;
    key.fovy=60;
    key.orientation=glm::quat(2,0,0,0);
    studio.updateKeyframe(0,key);
    check(studio.inspect().duration==1.5f && studio.document().path.keys[0].orientation.w==1.f,
          "Updated keyframe is normalized and recalculates duration");
    auto invalid=key;
    invalid.fovy=170;
    bool rejected=false;
    try { studio.updateKeyframe(0,invalid); } catch(const std::exception&) { rejected=true; }
    check(rejected && studio.document().path.keys[0].fovy==60, "Validation is atomic");
    studio.eraseKeyframe(0);
    check(studio.inspect().keyframes==1 && studio.inspect().selected==0, "Deletion updates selection");
    studio.replaceDocument(original);
    auto output=original.output;
    output.width=640;
    studio.configureOutput(output);
    check(studio.document().output.width==640 && studio.inspect().keyframes==2, "Restore and configure output");
    studio.close();
    rejected=false;
    try { studio.eraseKeyframe(0); } catch(const std::exception&) { rejected=true; }
    check(rejected && studio.inspect().keyframes==2, "Closed studio prevents changes");
}

void testDestructorFallback() {
    const auto calls = std::make_shared<HostCalls>();
    {
        CameraStudio studio(std::make_unique<MockCameraStudioHost>(calls));
        studio.open();
        check(calls->shutdown == 0, "Opening does not release resources");
    }
    check(calls->restore == 1 && calls->shutdown == 1 && calls->destroyed == 1,
          "Destructor restores and shuts down an open studio");
    check(calls->events.size() >= 2 && calls->events[calls->events.size()-2] == "restore" &&
          calls->events.back() == "shutdown", "Destructor preserves cleanup order");
}

void testPreviewThroughHost() {
    ImGuiContextScope gui;
    const auto calls = std::make_shared<HostCalls>();
    CameraStudio studio(std::make_unique<MockCameraStudioHost>(calls));
    studio.open();
    // 第一帧只建立面板与可见性；预览只通过宿主接口获得纹理。
    for(int i = 0; i < 2; ++i) { drawFrame(studio); studio.render(); }
    check(calls->render > 0, "Visible preview submits a host render request without GPU access");
    check(calls->lastPreview.width == 960 && calls->lastPreview.height == 540,
          "Interactive preview preserves the output aspect ratio at its resolution cap");
    check(glm::length(calls->lastPreview.pose.position - calls->camera.position) < 1e-5f &&
          std::abs(calls->lastPreview.pose.fovy - calls->camera.fovy) < 1e-5f,
          "Empty trajectory previews the current host camera");
    check(drawFrame(studio, calls->texture), "ImGui displays the texture supplied by the host");
    studio.close();
    const auto renders = calls->render;
    studio.render();
    check(calls->render == renders && calls->shutdown == 0, "Closed studio stops preview but retains host cache");
    studio.open();
    drawFrame(studio); studio.render();
    check(calls->render > renders, "Preview works after reopening");
    studio.shutdown();
    const auto afterShutdown = calls->total;
    drawFrame(studio); studio.render();
    check(calls->total == afterShutdown && calls->shutdown == 1, "Shutdown prevents later preview or host access");
}

} // namespace

int main() {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
#ifdef _MSC_VER
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    const std::array tests{
        std::pair{"close/reopen and terminal shutdown", &testCloseAndReopen},
        std::pair{"keyframe control", &testKeyframeControl},
        std::pair{"destructor cleanup fallback", &testDestructorFallback},
        std::pair{"preview through mock host", &testPreviewThroughHost},
    };
    size_t failures = 0;
    for(const auto& [name, test] : tests) {
        std::cout << "RUN: " << name << '\n';
        try { test(); std::cout << "PASS: " << name << '\n'; }
        catch(const std::exception& error) { ++failures; std::cerr << "FAIL: " << name << ": " << error.what() << '\n'; }
    }
    return failures == 0 ? 0 : 1;
}
