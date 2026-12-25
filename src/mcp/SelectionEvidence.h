#pragma once
#include "Tools.h"

namespace splat_mcp {
struct Scope;
std::string selectionSignature(const Scope& layer);
void selectionEvidenceTools(EditorApi& registry,SplatEditor* editor);
} // namespace splat_mcp
