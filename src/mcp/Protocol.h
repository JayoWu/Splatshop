#pragma once

#include "json/json.hpp"
#include <functional>
#include <map>
#include <string>

namespace splat_mcp {
using Json = nlohmann::json;
using Handler = std::function<Json(const Json&)>;

// Metadata, input checks and dispatch all use the same registration.
// No window, scene or CUDA dependencies in the protocol layer.
class Registry {
public:
    void tool(std::string name, std::string description, Json schema, Handler run,
              bool readOnly = false, bool destructive = false);
    void resource(std::string uri, std::string description, Handler read);
    Json catalog() const;
    Json handle(const Json& message) const;
private:
    struct Entry { Json metadata; Handler run; };
    std::map<std::string,Entry> tools, resources;
};

Json failure(const Json& id, int code, const std::string& message);
std::string encode(const Json& value);
Json parseMessage(const std::string& body);
} // namespace splat_mcp
