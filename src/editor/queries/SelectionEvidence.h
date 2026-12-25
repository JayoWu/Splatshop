#pragma once
#include "editor/EditorAccess.h"

namespace splat_editor {
struct Scope;
std::string selectionSignature(const Scope& layer);
void selectionEvidenceTools(EditorApi& registry,SplatEditor* editor);
} // namespace splat_editor
