#pragma once
#include "codec/Messages.h"

namespace splat_mcp {
using splat_editor::Json;
using splat_codec::encode;
using splat_codec::parseMessage;

// Non-owning JSON-RPC view. No separate operation handlers or scene state.
class Registry {
public:
    explicit Registry(const splat_editor::EditorApi& editor) : api(editor) {}
    Json catalog() const;
    Json handle(const Json& message) const;
private:
    const splat_editor::EditorApi& api;
};

Json failure(const Json& id, int code, const std::string& message);
} // namespace splat_mcp
