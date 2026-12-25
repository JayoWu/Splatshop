#pragma once
#include "editor/EditorApi.h"

// Shared by the local assistant pipe and the HTTP adapter. No server dependencies.
namespace splat_codec {
using splat_editor::Json;
std::string encode(const Json& value);
Json parseMessage(const std::string& body);
std::string base64(const std::string& binary);
Json toolResult(const splat_editor::EditorApi& api, const std::string& name,
                const Json& args, bool structured = true);
}
