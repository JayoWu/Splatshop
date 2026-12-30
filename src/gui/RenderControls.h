#pragma once
#include "imgui_internal.h"
#include "render/RenderBackendRegistry.h"

namespace splat_render {
// This project uses the ImGui API predating BeginDisabled.
template<class Draw>
void control(bool enabled, Draw draw) {
	if(!enabled){
		ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.45f);
	}
	draw();
	if(!enabled){
		ImGui::PopStyleVar();
		ImGui::PopItemFlag();
	}
}
} // namespace splat_render
