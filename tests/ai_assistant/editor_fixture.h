#pragma once
#include "ai_assistant/Session.h"
#include <iostream>
#include <stdexcept>

using assistant::Json;

inline Json receive() {
    std::string line;
    if (!std::getline(std::cin,line)) throw std::runtime_error("Test fixture closed.");
    return Json::parse(line);
}

inline Json exchangeWithFixture(const Json& event) {
    std::cout << event.dump() << std::endl;
    return receive();
}

inline void registerFixture(splat_editor::EditorApi& api,const Json& setup) {
    for (const auto& tool : setup.at("tools")) {
        auto name=tool.at("name").get<std::string>();
        api.tool(name,"Fixture",tool.at("inputSchema"),[name](const Json& args) {
            auto reply=exchangeWithFixture({{"call",name},{"args",args}});
            if (reply.contains("error")) throw std::runtime_error(reply.at("error").get<std::string>());
            return reply.at("result");
        },tool.at("annotations").value("readOnlyHint",false));
    }
}
