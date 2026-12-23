#pragma once
#include "imgui.h"
#include <string_view>

namespace assistant {
inline bool hasMessage(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

inline bool promptInput(char* text, size_t capacity, float height, bool busy) {
    const auto& io = ImGui::GetIO();
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue;
    // ImGui normally validates on Ctrl+Enter. Invert that behavior only
    // when needed so Shift always inserts a newline, including on the keypad.
    if (io.KeyCtrl == io.KeyShift) flags |= ImGuiInputTextFlags_CtrlEnterForNewLine;
    const bool submit = ImGui::InputTextMultiline("##prompt", text, capacity, {-1,height}, flags);
    return submit && !busy && hasMessage(text);
}
} // namespace assistant
