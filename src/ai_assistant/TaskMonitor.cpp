#include "TaskMonitor.h"
#include <stdexcept>

namespace assistant {
void TaskMonitor::begin(const Json& args) {
    if (current()) throw std::logic_error("Previous task is still running.");
    // Keep at most four reviews, each containing up to nine bounded JPEGs.
    if (tasks.size()>=4) tasks.pop_back();
    auto& t=tasks.emplace_front();
    t.id=++sequence;
    t.layer=args.at("id").get<int>();
    t.skill=args.at("skill").get<std::string>();
    t.mode=args.at("mode").get<std::string>();
}

void TaskMonitor::progress(const Json& event) {
    auto& t=tasks.front();
    t.phase=event.at("phase").get<std::string>();
    if (t.phase=="propose") t.attempt=event.at("attempt").get<int>();
    if (t.phase=="candidate") {
        t.stage=1;
        t.stages[1]={};
    }
    if (t.phase=="result") t.stage=2;
    auto& stage=t.stages[t.stage];
    if (event.contains("reasons"))
        stage.reasons=event.at("reasons").get<std::vector<std::string>>();
    if (!event.contains("views")) return;
    if (event.at("views").size()!=3) throw std::invalid_argument("Expected three review views.");
    stage.selected=event.at("selected").get<long long>();
    stage.live=event.at("live").get<long long>();
    stage.metrics.clear();
    for (const auto& view:event.at("views"))
        stage.metrics.push_back({view.at("yaw").get<float>(),view.at("projected").get<float>(),
                              view.at("coverage").get<float>(),view.at("depth").get<float>()});
}

void TaskMonitor::observe(const std::string& name, const Json& reply) {
    auto& t=tasks.front();
    if (name=="viewport_capture") {
        auto& images=t.stages[t.stage].images;
        const auto& part=reply.at("content").at(0);
        if (images.size()<3 && part.value("mimeType","")=="image/jpeg") {
            const auto& data=part.at("data").get_ref<const std::string&>();
            if (data.size()<=2*1024*1024) images.push_back(data);
        }
    } else if (name=="transaction_finish") {
        const auto& receipt=reply.at("structuredContent");
        if (receipt.value("accepted",false)) t.editId=receipt.at("reviewId").get<int>();
    }
}

void TaskMonitor::end(const std::string& state, const std::string& message) {
    if (auto* t=current()) {
        t->running=t->paused=false;
        t->state=state;
        t->message=message;
        // A worker can be stopped just after native acceptance, before skill_end.
        if (t->editId && state!="taken over" && state!="failed")
            t->state=t->mode=="isolate" ? "isolated" : "selected";
        if (state=="isolated" && !t->editId) {
            t->state="failed";
            t->message="No confirmed edit. Inspect the scene and history.";
        }
    }
}

bool TaskMonitor::undo(const splat_editor::EditorApi& api, int taskId) {
    for (auto& t:tasks) {
        if (t.id!=taskId || !t.editId || t.running) continue;
        try {
            api.invoke("history_step",{{"action","undo"},{"expectedEditId",t.editId}});
            t.editId=0;
            t.state="undone";
            t.message="Task undone. Use Redo to reapply it.";
            return true;
        } catch (const std::exception& e) {
            t.message=e.what();
        }
    }
    return false;
}
} // namespace assistant
