#include "SplatEditor.h"
#include "editor/Transaction.h"
#include "editor/EditorAccess.h"
#include <algorithm>
#include <atomic>
#include <climits>
#include <stdexcept>

namespace splat_editor {
namespace {
struct GroupAction final : Action {
    std::vector<std::shared_ptr<Action>> steps;
    // Only provisional actions hold the displaced redo branch. A later edit
    // must never be undone by a delayed inspection or another client's reply.
    std::vector<std::shared_ptr<Action>> previousRedo;
    int reviewId=0, acceptedId=0;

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
        "experiment_apply","selection_all","selection_clear","selection_invert","selection_delete","selection_keep",
        "selection_restore","selection_transform","selection_duplicate",
        "paint_color","color_correction","align_three_points","mesh_settings","pointcloud_settings"
    };
    return names;
}

Json runTransaction(SplatEditor& editor, const EditorApi& api, const Json& args) {
    const auto& commands=args.at("commands");
    preflight(api,commands);
    requireEditableScene(editor);
    if (args.contains("expectedSelection")) {
        const auto& expected=args.at("expectedSelection");
        const auto actual=api.invoke("selection_inspect",{{"id",expected.at("id")}});
        if (actual.at("signature")!=expected.at("signature"))
            throw std::runtime_error("Selection changed before transaction. Inspect again.");
    }
    Json result={{"label",args.value("label","Transaction")},{"results",Json::array()},{"changed",false}};
    auto& results=result.at("results");
    auto group=std::make_shared<GroupAction>();
    group->steps.reserve(commands.size());
    if (args.value("review",false)) {
        static std::atomic<uint64_t> nextReview{1};
        auto id=nextReview.fetch_add(1);
        if (id>INT_MAX) throw std::runtime_error("Review IDs exhausted.");
        group->reviewId=static_cast<int>(id);
        group->previousRedo.assign(editor.history.end()+editor.history_offset,editor.history.end());
    }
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
        if (group->reviewId) result["reviewId"]=group->reviewId;
    }
    return result;
}

Json finishReview(SplatEditor& editor, const Json& args) {
    requireEditableScene(editor);
    auto action=(editor.history_offset==0 && !editor.history.empty())
        ? std::dynamic_pointer_cast<GroupAction>(editor.history.back()) : nullptr;
    if (!action || !action->reviewId || action->reviewId!=args.at("reviewId").get<int>())
        throw std::runtime_error("The review is no longer the latest edit. No history was changed.");
    bool accept=args.at("action")=="accept";
    if (!accept) {
        auto& history=editor.history;
        history.reserve(history.size()+action->previousRedo.size());
        action->undo();
        history.pop_back();
        history.insert(history.end(),action->previousRedo.begin(),action->previousRedo.end());
        editor.history_offset=-static_cast<int>(action->previousRedo.size());
    }
    if (accept) action->acceptedId=action->reviewId;
    action->reviewId=0;
    action->previousRedo.clear();
    return {{"accepted",accept},{"reviewId",args.at("reviewId")}};
}

void undoReviewedEdit(SplatEditor& editor, int expectedId) {
    requireEditableScene(editor);
    auto action=(editor.history_offset==0 && !editor.history.empty())
        ? std::dynamic_pointer_cast<GroupAction>(editor.history.back()) : nullptr;
    if (expectedId<=0 || !action || action->acceptedId!=expectedId)
        throw std::runtime_error("This task is no longer the latest edit. No history was changed.");
    editor.undo();
}
} // namespace splat_editor
