// Host the production Session/Runner. Only the EditorApi handlers and button
// clicks come from the fixture, either a fake scene or the isolated Truck app.
#include "ai_assistant/Session.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

using assistant::Json;

Json receive() {
    std::string line;
    if (!std::getline(std::cin,line)) throw std::runtime_error("Test fixture closed.");
    return Json::parse(line);
}

Json exchangeWithFixture(const Json& event) {
    std::cout << event.dump() << std::endl;
    return receive();
}

int main() try {
    auto setup=receive();
    splat_editor::EditorApi api;
    for (const auto& tool : setup.at("tools")) {
        auto name=tool.at("name").get<std::string>();
        api.tool(name,"Fixture",tool.at("inputSchema"),[name](const Json& args) {
            auto reply=exchangeWithFixture({{"call",name},{"args",args}});
            if (reply.contains("error")) throw std::runtime_error(reply.at("error").get<std::string>());
            return reply.at("result");
        },tool.at("annotations").value("readOnlyHint",false));
    }
    assistant::Session session(api);
    for (const auto& command:setup.at("commands")) {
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
            if (session.needsApproval()) {
                auto action=exchangeWithFixture({{"approve",session.proposal()}});
                if (action=="stop") session.cancel();
                else session.decide(action=="allow");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::cout << Json{{"done",session.status},{"last",session.transcript.back().text}}.dump() << std::endl;
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
