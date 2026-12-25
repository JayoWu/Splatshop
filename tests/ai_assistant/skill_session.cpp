// Host the production Session/Runner. Only the EditorApi handlers and button
// clicks come from the fixture, either a fake scene or the isolated Truck app.
#include "editor_fixture.h"
#include <chrono>

int main() try {
    auto setup=receive();
    splat_editor::EditorApi api;
    registerFixture(api,setup);
    assistant::Session session(api);
    int index=0;
    for (const auto& command:setup.at("commands")) {
        const auto controls=setup.value("controls",Json::object()).value(std::to_string(index++),Json::array());
        auto requested=[&](const char* name) {
            for (const auto& item:controls) if (item==name) return true;
            return false;
        };
        bool paused=false;
        session.transcript.push_back({"user",command.get<std::string>()});
        Json request={{"action","chat"},{"toolMode","auto"}};
        if (setup.contains("port") && setup.at("port").is_number_integer()) {
            request["provider"]="custom";
            request["model"]="fixture";
            request["key"]="fixture-only";
            request["base"]="http://127.0.0.1:"+std::to_string(setup.at("port").get<int>())+"/v1";
        }
        session.start(std::move(request));
        auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(90);
        while (session.busy()) {
            if (std::chrono::steady_clock::now()>timeout) throw std::runtime_error("Worker timeout");
            session.poll();
            if (!paused && session.canPause() && (requested("pause") || requested("takeover")) &&
                    session.tasks().front().stage==1 && session.tasks().front().stages[1].images.size()==2) {
                session.setPaused(true);
                for (int i=0;i<20;++i) {
                    session.poll();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                auto& task=session.tasks().front();
                if (!task.paused || task.stages[1].images.size()!=2 || !session.busy())
                    throw std::runtime_error("Paused task continued running.");
                paused=true;
                if (requested("takeover")) session.takeOver();
                else session.setPaused(false);
            }
            if (session.needsApproval()) {
                auto action=exchangeWithFixture({{"approve",session.proposal()}});
                if (action=="stop") session.cancel();
                else if (action=="select") {
                    if (!session.canTakeSelection()) throw std::runtime_error("No verified selection.");
                    session.takeOver(true);
                }
                else session.decide(action=="allow");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Json result={{"done",session.status},{"last",session.transcript.back().text},{"paused",paused}};
        if (!session.tasks().empty()) {
            auto& task=session.tasks().front();
            result["task"]={{"id",task.id},{"state",task.state},{"attempt",task.attempt},{"editId",task.editId},
                            {"selected",task.stages[1].selected},{"live",task.stages[1].live},
                            {"candidatePassed",task.passed(1)},{"resultPassed",task.passed(2)}};
            for (const auto& stage:task.stages)
                result["task"]["images"].push_back(stage.images.size());
            if (requested("undo")) {
                result["undone"]=session.undoTask(task.id);
                result["undoMessage"]=task.message;
                if (session.undoTask(task.id)) throw std::runtime_error("Repeated task undo succeeded.");
            }
            if (task.running || task.paused || session.tasks().size()>4) throw std::runtime_error("Stale task");
        }
        std::cout << result.dump() << std::endl;
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
