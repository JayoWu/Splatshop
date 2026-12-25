#include "EditorRuntime.h"
#include "Transaction.h"
#include "mcp/Tools.h"
#include <climits>

namespace splat_editor {
EditorRuntime::EditorRuntime(SplatEditor* editor) {
    using splat_mcp::object;
    using splat_mcp::arrayOf;
    using splat_mcp::integer;
    splat_mcp::registerEditorTools(operations,editor);

    // The payload schema depends on the operation name. Both dispatchers
    // preflight the exact registered schema before starting any editor work.
    auto command=[](const std::vector<std::string>& names) {
        auto args=splat_mcp::object();
        args["additionalProperties"]=true;
        return splat_mcp::object({{"name",{{"type","string"},{"enum",names}}},
                                  {"arguments",args}},{"name","arguments"});
    };
    operations.tool("editor_transaction",
        "Apply 1-32 synchronous undoable commands in order as one history entry. "
        "Use exact tool arguments. layer_set supports transforms only. No files, captures or jobs. "
        "Optional expectedSelection checks a layer signature. review=true makes an immediately visible, "
        "undoable edit. Finish a changed review with transaction_finish.",
        object({{"label",{{"type","string"}}},{"commands",arrayOf(command(transactionCommands()),1,32)},
                {"review",splat_mcp::boolean()},
                {"expectedSelection",object({{"id",integer(0,INT_MAX)},{"signature",{{"type","string"}}}},{"id","signature"})}},
               {"commands"}),
        [this,editor](const Json& p){
            if (!editor) throw std::logic_error("Editor unavailable.");
            return runTransaction(*editor,operations,p);
        },false,true);

    operations.tool("transaction_finish","Accept or discard the latest provisional transaction by reviewId. "
        "Discard restores the prior redo branch. Later edits prevent automatic rollback.",
        object({{"reviewId",integer(1,INT_MAX)},{"action",splat_mcp::oneOf({"accept","discard"})}},{"reviewId","action"}),
        [editor](const Json& p) {
            if (!editor) throw std::logic_error("Editor unavailable.");
            return finishReview(*editor,p);
        },false,true);

    std::vector<std::string> asynchronous={"mesh_proxy_build"};
    if (operations.has("selector_preview")) asynchronous.emplace_back("selector_preview");
    operations.tool("job_start","Start a tracked asynchronous preview or proxy build. Pass the named "
        "operation's arguments. Check job_state with the returned id. Only one running job at a time.",
        command(asynchronous),[this](const Json& p){return jobs.start(operations,p);},false,true);
    const auto byId=object({{"id",integer(1,INT_MAX)}},{"id"});
    operations.tool("job_state","Read a job by id. Progress is phase-based. Succeeded jobs include a result.",
        byId,[this](const Json& p){return jobs.state(p.at("id").get<int>());},true);
    operations.tool("job_list","List the most recent jobs in this editor, newest first.",
        object(),[this](const Json&){return jobs.list();},true);
    operations.tool("job_cancel","Cancel a running job by id. A cancelling proxy may need time to drain.",
        byId,[this](const Json& p){return jobs.cancel(operations,p.at("id").get<int>());},false,true);
}
} // namespace splat_editor
