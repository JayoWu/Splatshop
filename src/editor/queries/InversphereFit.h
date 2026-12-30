#pragma once

#include "render/SphereInversion.h"

struct SplatEditor;

namespace splat_editor {
// Editor thread only. Visible world-space Gaussian centers; a selection takes precedence.
SphereInversionSettings fitInversphere(SplatEditor& editor, const SphereInversionSettings& settings);
}
