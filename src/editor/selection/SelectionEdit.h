#pragma once
#include "SelectionRules.h"
#include "SpatialRules.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct SNSplats;
struct SplatEditor;

namespace splat_editor {
using LayerId=std::optional<int64_t>;
using SplatsLayer=std::shared_ptr<SNSplats>;

struct KeepExpectation {
    size_t selected, live;
    std::optional<std::string> signature;
};
struct SelectionResult {
    size_t affected=0, selected=0, deleted=0;
};

// Host adapters decide when editing is allowed (including VR and assistant
// approvals). All paths resolve layer visibility, locking and loading here.
std::vector<SplatsLayer> selectionLayers(SplatEditor& editor, LayerId id, bool inspect=false);
SelectionResult editSelection(SplatEditor& editor, SelectionOp op, LayerId layer={},
                              const std::optional<KeepExpectation>& expected={});

// Spatial selection tools compute custom masks, then use the same action as
// the fixed operations. Words describe changed rows, not the resulting state.
struct SelectionMask {
    SplatsLayer layer;
    std::vector<uint32_t> words;
};
void commitSelectionMasks(SplatEditor& editor, std::span<const SelectionMask> masks);

// The desktop can add samples at frame rate. Only commit reads counters,
// mutates selection/deletion and creates a history entry. Editor API commands
// use the same stroke with one sample and no transient highlighting.
class SpatialStroke {
    struct State;
    std::unique_ptr<State> state;
public:
    SpatialStroke(SplatEditor&,SpatialMode,LayerId layer={});
    ~SpatialStroke();
    void sample(const SpatialShape&,bool preview);
    SelectionResult commit();
};

// Hover feedback has no history or retained mask. nullptr clears the preview.
void previewSpatial(SplatEditor&,SpatialMode,const SpatialShape* shape);
} // namespace splat_editor
