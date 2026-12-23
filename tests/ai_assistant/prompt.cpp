// Exercise the actual composer in a headless ImGui context, including key releases.
#include "ai_assistant/Prompt.h"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void check(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}
}

int main() try {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {640,480};
    io.KeyMap[ImGuiKey_Enter] = 13;
    io.KeyMap[ImGuiKey_KeyPadEnter] = 14;
    io.Fonts->AddFontDefault();
    io.Fonts->Build();
    char text[256]{};
    bool busy = false;
    auto frame = [&](bool focus = false) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({480,320});
        ImGui::Begin("Assistant");
        if (focus) ImGui::SetKeyboardFocusHere();
        bool submit = assistant::promptInput(text,sizeof(text),64,busy);
        ImGui::End();
        ImGui::EndFrame();
        return submit;
    };
    auto focus = [&] {
        frame(true);
        frame();
        frame();
    };
    auto enter = [&](bool shift = false, bool ctrl = false, int key = 13) {
        io.KeysDown[key] = true;
        io.KeyCtrl = ctrl;
        io.KeyShift = shift;
        bool submit = frame();
        io.KeyCtrl = io.KeyShift = io.KeysDown[key] = false;
        check(!frame(),"Key release resubmitted prompt");
        return submit;
    };
    focus();
    io.AddInputCharactersUTF8("  ");
    frame();
    check(!enter(),"Whitespace submitted");
    focus();
    io.AddInputCharactersUTF8("\xe6\xb5\x8b\xe8\xaf\x95");
    frame();
    check(!enter(true),"Shift+Enter submitted");
    io.AddInputCharactersUTF8("second");
    frame();
    check(std::string(text).ends_with("\xe6\xb5\x8b\xe8\xaf\x95\nsecond"),"Multiline UTF-8 input lost");
    check(enter(),"Enter did not submit");
    check(!enter(),"Unfocused Enter submitted");
    focus();
    check(enter(false,true),"Ctrl+Enter did not submit");
    focus();
    check(enter(false,false,14),"Keypad Enter did not submit");
    focus();
    busy = true;
    check(!enter() && std::string(text).ends_with("second"),"Busy composer sent or lost a draft");
    ImGui::DestroyContext();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
