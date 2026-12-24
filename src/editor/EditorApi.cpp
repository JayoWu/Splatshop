#include "EditorApi.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace splat_editor {
namespace {
void validateValue(const Json& value, const Json& schema, const std::string& path) {
    auto reject = [&](const std::string& reason) { throw std::invalid_argument(path + ": " + reason); };
    const auto& type = schema.at("type");
    if (type == "object") {
        if (!value.is_object()) reject("expected an object");
        const auto& properties = schema.at("properties");
        if (schema.contains("required")) for (const auto& key : schema.at("required"))
            if (!value.contains(key.get<std::string>())) reject("missing " + key.get<std::string>());
        for (auto& [key, item] : value.items()) {
            if (!properties.contains(key)) {
                // Nested command payloads are validated by their own operation's schema.
                if (schema.value("additionalProperties",false)) continue;
                reject("unknown field " + key);
            }
            validateValue(item,properties.at(key),path+"."+key);
        }
    } else if (type == "array") {
        if (!value.is_array() || value.size() < schema.at("minItems").get<size_t>() ||
            value.size() > schema.at("maxItems").get<size_t>()) reject("invalid array length");
        for (size_t i=0; i<value.size(); ++i)
            validateValue(value[i],schema.at("items"),path+"["+std::to_string(i)+"]");
    } else if (type == "string") {
        if (!value.is_string() || value.get_ref<const std::string&>().size() > 4096 ||
            value.get_ref<const std::string&>().find(char(0)) != std::string::npos)
            reject("expected a short string");
    } else if (type == "boolean") {
        if (!value.is_boolean()) reject("expected a boolean");
    } else if (type == "number" || type == "integer") {
        if (!value.is_number() || (type=="integer" && !value.is_number_integer()))
            reject("expected "+type.get<std::string>());
        double x=value.get<double>();
        if (!std::isfinite(x) || x<schema.at("minimum").get<double>() || x>schema.at("maximum").get<double>())
            reject("outside permitted range");
    } else reject("unknown schema type");
    if (schema.contains("enum")) {
        auto& values = schema.at("enum");
        if (std::find(values.begin(),values.end(),value)==values.end()) reject("unsupported value");
    }
}
} // namespace

void EditorApi::tool(std::string name,std::string description,Json schema,Handler run,bool readOnly,bool destructive) {
    checkThread();
    Json meta={{"name",name},{"description",description},{"inputSchema",schema},
        {"annotations",{{"readOnlyHint",readOnly},{"destructiveHint",destructive},{"openWorldHint",false}}}};
    if (!tools.emplace(name,Entry{meta,std::move(run)}).second) throw std::logic_error("Duplicate tool "+name);
}

void EditorApi::resource(std::string uri,std::string description,Handler read) {
    checkThread();
    Json meta={{"uri",uri},{"name",uri.substr(uri.find("://")+3)},{"description",description},
               {"mimeType","application/json"}};
    if (!resources.emplace(uri,Entry{meta,std::move(read)}).second) throw std::logic_error("Duplicate resource "+uri);
}

Json EditorApi::catalog() const {
    Json t=Json::array(),r=Json::array();
    for (const auto& [name,e]:tools) t.push_back(e.metadata);
    for (const auto& [uri,e]:resources) r.push_back(e.metadata);
    return {{"tools",t},{"resources",r}};
}

void EditorApi::checkThread() const {
    if (owner!=std::this_thread::get_id())
        throw std::logic_error("Editor operations require the owning thread.");
}

void EditorApi::validate(const std::string& name,const Json& args) const {
    auto it=tools.find(name);
    if (it==tools.end()) throw std::invalid_argument("Unknown editor operation: "+name);
    validateValue(args,it->second.metadata.at("inputSchema"),"arguments");
}

Json EditorApi::invoke(const std::string& name,const Json& args) const {
    checkThread();
    validate(name,args);
    return tools.at(name).run(args);
}

Json EditorApi::read(const std::string& uri) const {
    checkThread();
    if (!hasResource(uri)) throw std::invalid_argument("Unknown editor resource: "+uri);
    return resources.at(uri).run(Json::object());
}
} // namespace splat_editor
