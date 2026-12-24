#pragma once
#include "editor/EditorApi.h"

namespace splat_mcp {
using splat_editor::Json;

// Non-owning JSON-RPC view. No separate operation handlers or scene state.
class Registry {
public:
    explicit Registry(const splat_editor::EditorApi& editor) : api(editor) {}
    Json catalog() const;
    Json handle(const Json& message) const;
private:
    const splat_editor::EditorApi& api;
};

Json toolResult(const splat_editor::EditorApi& api,const std::string& name,const Json& args,bool structured=true);
Json failure(const Json& id, int code, const std::string& message);
std::string encode(const Json& value);
Json parseMessage(const std::string& body);
} // namespace splat_mcp
