#pragma once
#include "json/json.hpp"
#include <functional>
#include <map>
#include <string>
#include <thread>

namespace splat_editor {
using Json = nlohmann::json;
using Handler = std::function<Json(const Json&)>;

// One operation catalog per editor, shared by native callers and transport
// adapters. Register on startup. Only the owning thread may touch editor state.
class EditorApi {
public:
    EditorApi() = default;
    EditorApi(const EditorApi&) = delete;
    EditorApi& operator=(const EditorApi&) = delete;

    void tool(std::string name, std::string description, Json schema, Handler run,
              bool readOnly = false, bool destructive = false);
    void resource(std::string uri, std::string description, Handler read);
    bool has(const std::string& name) const { return tools.contains(name); }
    bool hasResource(const std::string& uri) const { return resources.contains(uri); }
    Json catalog() const;
    void validate(const std::string& name, const Json& arguments) const;
    Json invoke(const std::string& name, const Json& arguments = Json::object()) const;
    Json read(const std::string& uri) const;

private:
    void checkThread() const;
    struct Entry { Json metadata; Handler run; };
    const std::thread::id owner = std::this_thread::get_id();
    std::map<std::string,Entry> tools, resources;
};
} // namespace splat_editor
