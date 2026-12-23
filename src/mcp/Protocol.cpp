#include "Protocol.h"
#include <cmath>
#include <stdexcept>

namespace splat_mcp {
namespace {
constexpr const char* latest = "2025-11-25";
const Json versions = {"2025-11-25","2025-06-18","2025-03-26","2024-11-05"};

void validate(const Json& value, const Json& schema, const std::string& path) {
    auto reject = [&](const std::string& reason) { throw std::invalid_argument(path + ": " + reason); };
    const auto& type = schema.at("type");
    if (type == "object") {
        if (!value.is_object()) reject("expected an object");
        const auto& properties = schema.at("properties");
        if (schema.contains("required")) for (const auto& key : schema.at("required"))
            if (!value.contains(key.get<std::string>())) reject("missing " + key.get<std::string>());
        for (auto& [key, item] : value.items()) {
            if (!properties.contains(key)) reject("unknown field " + key);
            validate(item,properties.at(key),path+"."+key);
        }
    } else if (type == "array") {
        if (!value.is_array() || value.size() < schema.at("minItems").get<size_t>() ||
            value.size() > schema.at("maxItems").get<size_t>()) reject("invalid array length");
        for (size_t i=0; i<value.size(); ++i)
            validate(value[i],schema.at("items"),path+"["+std::to_string(i)+"]");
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

Json serverInfo() {
    return {{"protocolVersion",latest},{"capabilities",{{"resources",Json::object()},{"tools",Json::object()}}},
            {"serverInfo",{{"name","splatshop"},{"version","1.0.0"}}},
            {"instructions","Read splatshop://scene/state or call editor_state first. Use layer IDs. Poll mesh_proxy_state until preview before deforming. Capture the viewport to check changes."}};
}
} // namespace

std::string encode(const Json& value) {
    return value.dump(-1,' ',false,Json::error_handler_t::replace);
}

Json parseMessage(const std::string& body) {
    if (body.size()>256*1024) throw std::invalid_argument("Request too large");
    return Json::parse(body,[](int depth,Json::parse_event_t,Json&) {
        if (depth>32) throw std::invalid_argument("Request too deeply nested");
        return true;
    });
}

Json failure(const Json& id,int code,const std::string& message) {
    return {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",code},{"message",message}}}};
}

void Registry::tool(std::string name,std::string description,Json schema,Handler run,bool readOnly,bool destructive) {
    Json meta={{"name",name},{"description",description},{"inputSchema",schema},
        {"annotations",{{"readOnlyHint",readOnly},{"destructiveHint",destructive},{"openWorldHint",false}}}};
    if (!tools.emplace(name,Entry{meta,std::move(run)}).second) throw std::logic_error("Duplicate tool "+name);
}

void Registry::resource(std::string uri,std::string description,Handler read) {
    Json meta={{"uri",uri},{"name",uri.substr(uri.find("://")+3)},{"description",description},
               {"mimeType","application/json"}};
    if (!resources.emplace(uri,Entry{meta,std::move(read)}).second) throw std::logic_error("Duplicate resource "+uri);
}

Json Registry::catalog() const {
    Json t=Json::array(),r=Json::array();
    for (const auto& [name,e]:tools) t.push_back(e.metadata);
    for (const auto& [uri,e]:resources) r.push_back(e.metadata);
    return {{"initialize",serverInfo()},{"versions",versions},{"tools",t},{"resources",r}};
}

Json Registry::handle(const Json& req) const {
    if (!req.is_object() || !req.contains("jsonrpc") || req.at("jsonrpc")!="2.0" ||
        !req.contains("method") || !req.at("method").is_string())
        return failure(nullptr,-32600,"Invalid JSON-RPC request");
    if (!req.contains("id")) return nullptr; // notifications never execute a tool
    auto id=req.at("id");
    if (!id.is_string() && !id.is_number_integer()) return failure(nullptr,-32600,"Invalid request id");
    auto ok=[&](Json result)->Json { return {{"jsonrpc","2.0"},{"id",id},{"result",std::move(result)}}; };
    const auto& method=req.at("method");
    auto p=req.value("params",Json::object());
    if (!p.is_object()) return failure(id,-32602,"Expected an object for params");
    if (method=="initialize") {
        if (!p.contains("protocolVersion") || !p.at("protocolVersion").is_string())
            return failure(id,-32602,"Missing protocolVersion");
        auto info=serverInfo();
        if (std::find(versions.begin(),versions.end(),p.at("protocolVersion"))!=versions.end())
            info["protocolVersion"]=p.at("protocolVersion");
        return ok(info);
    }
    if (method=="ping") return ok(Json::object());
    if (method=="tools/list") return ok({{"tools",catalog().at("tools")}});
    if (method=="resources/list") return ok({{"resources",catalog().at("resources")}});
    if (method=="resources/templates/list") return ok({{"resourceTemplates",Json::array()}});
    if (method=="resources/read") {
        if (!p.contains("uri") || !p.at("uri").is_string()) return failure(id,-32602,"Missing resource URI");
        const auto uri=p.at("uri").get<std::string>();
        auto it=resources.find(uri);
        if (it==resources.end()) return failure(id,-32002,"Unknown resource");
        try {
            auto text=encode(it->second.run(Json::object()));
            return ok({{"contents",Json::array({{{"uri",uri},{"mimeType","application/json"},{"text",text}}})}});
        } catch(const std::exception& err) { return failure(id,-32603,err.what()); }
    }
    if (method!="tools/call") return failure(id,-32601,"Method not found");
    if (!p.contains("name") || !p.at("name").is_string()) return failure(id,-32602,"Missing tool name");
    auto it=tools.find(p.at("name").get<std::string>());
    if (it==tools.end()) return failure(id,-32602,"Unknown tool");
    auto args=p.value("arguments",Json::object());
    try {
        validate(args,it->second.metadata.at("inputSchema"),"arguments");
        auto result=it->second.run(args);
        Json content=Json::array();
        if (result.contains("_image")) {
            content.push_back(std::move(result.at("_image")));
            result.erase("_image");
        }
        content.push_back({{"type","text"},{"text",encode(result)}});
        return ok({{"content",std::move(content)},{"structuredContent",std::move(result)},{"isError",false}});
    } catch(const std::exception& err) {
        return ok({{"isError",true},{"content",Json::array({{{"type","text"},{"text",err.what()}}})}});
    }
}
} // namespace splat_mcp
