#pragma once
#include "editor/EditorAccess.h"

class TsogSceneNode;
namespace splat_editor {
Json clipState(TsogSceneNode& clip);
Json capture(int limit);
}
