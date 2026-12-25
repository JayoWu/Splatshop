#pragma once

#include "editor/EditorApi.h"
#include <string>
#include <vector>

struct SplatEditor;

namespace splat_editor {
const std::vector<std::string>& transactionCommands();

// Synchronous, render thread only. A transaction never spans frames or client requests.
Json runTransaction(SplatEditor& editor, const EditorApi& api, const Json& args);
Json finishReview(SplatEditor& editor, const Json& args);
void undoReviewedEdit(SplatEditor& editor, int expectedId);
} // namespace splat_editor
