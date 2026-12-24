#include "SplatEditor.h"
#include "editor/Transaction.h"
#include "mcp/EditorAccess.h"
#include <algorithm>
#include <stdexcept>

namespace splat_editor {
namespace {
struct GroupAction final : Action {
    std::vector<std::shared_ptr<Action>> steps;

    void undo() override {
        for (auto it=steps.rbegin(); it!=steps.rend(); ++it) (*it)->undo();
    }
    void redo() override {
        for (auto& step:steps) step->redo();
    }
    int64_t byteSize() override {
        int64_t total=0;
        for (auto& step:steps) total+=step->byteSize();
        return total;
    }
};

// addAction normally drops the redo branch on the first edit. Temporarily collect
// the existing handlers' undo actions in a fresh stack, even on exceptional exit.
class Recording {
    SplatEditor& editor;
    GroupAction& group;
    const int offset;
public:
    Recording(SplatEditor& e, GroupAction& g) : editor(e), group(g), offset(e.history_offset) {
        editor.history.swap(group.steps);
        editor.history_offset=0;
    }
    Recording(const Recording&)=delete;
    Recording& operator=(const Recording&)=delete;
    ~Recording() {
        editor.history.swap(group.steps);
        editor.history_offset=offset;
    }
};

void preflight(const EditorApi& api, const Json& commands) {
    if (!commands.is_array() || commands.empty() || commands.size()>32)
        throw std::invalid_argument("A transaction requires 1 to 32 commands.");
    const auto& allowed=transactionCommands();
    for (const auto& command:commands) {
        const auto& name=command.at("name").get_ref<const std::string&>();
        const auto& params=command.at("arguments");
        if (std::find(allowed.begin(),allowed.end(),name)==allowed.end())
            throw std::invalid_argument("Unsupported transaction command "+name+".");
        api.validate(name,params);
        if (name=="layer_set" && (!params.contains("transform") || params.contains("select") || params.contains("visible")))
            throw std::invalid_argument("Transactional layer_set supports only id and transform.");
    }
}

Json runStep(const EditorApi& api, const Json& command, size_t index) {
    const auto& name=command.at("name").get_ref<const std::string&>();
    try {
        return api.invoke(name,command.at("arguments"));
    } catch (const std::exception& err) {
        throw std::runtime_error("Transaction command "+std::to_string(index)+" ("+name+") failed. "+err.what());
    }
}
} // namespace

const std::vector<std::string>& transactionCommands() {
    // Only synchronous operations whose mutations register editor history.
    static const std::vector<std::string> names={
        "layer_create","layer_rename","layer_lock","layer_set",
        "select_box","select_sphere","select_rectangle","select_brush",
        "selection_clear","selection_invert","selection_delete","selection_keep",
        "selection_restore","selection_transform","selection_duplicate",
        "paint_color","color_correction","align_three_points","mesh_settings","pointcloud_settings"
    };
    return names;
}

Json runTransaction(SplatEditor& editor, const EditorApi& api, const Json& args) {
    const auto& commands=args.at("commands");
    preflight(api,commands);
    splat_mcp::requireEditableScene(editor);
    Json result={{"label",args.value("label","Transaction")},{"results",Json::array()},{"changed",false}};
    auto& results=result.at("results");
    auto group=std::make_shared<GroupAction>();
    group->steps.reserve(commands.size());
    // Allocate the commit slot before making any scene changes.
    if (editor.history.size()==editor.history.capacity())
        editor.history.reserve(2*editor.history.size()+1);
    try {
        Recording recording(editor,*group);
        for (const auto& command:commands)
            results.push_back(runStep(api,command,results.size()+1));
    } catch (...) {
        try {
            group->undo();
        } catch (const std::exception& err) {
            throw std::runtime_error(std::string("Transaction rollback failed. Check the scene. ")+err.what());
        }
        throw;
    }
    if (!group->steps.empty()) {
        editor.addAction(group);
        result["changed"]=true;
    }
    return result;
}
} // namespace splat_editor
