#include "Protocol.h"
#include <algorithm>
#include <stdexcept>

namespace splat_mcp {
namespace {
constexpr const char* latest = "2025-11-25";
const Json versions = {"2025-11-25","2025-06-18","2025-03-26","2024-11-05"};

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

Json Registry::catalog() const {
    auto result=api.catalog();
    result["initialize"]=serverInfo();
    result["versions"]=versions;
    return result;
}

Json toolResult(const splat_editor::EditorApi& api,const std::string& name,const Json& args,bool structured) {
    try {
        auto result=api.invoke(name,args);
        Json content=Json::array();
        if (result.contains("_image")) {
            content.push_back(std::move(result.at("_image")));
            result.erase("_image");
        }
        content.push_back({{"type","text"},{"text",encode(result)}});
        Json reply={{"content",std::move(content)},{"isError",false}};
        if (structured) reply["structuredContent"]=std::move(result);
        return reply;
    } catch(const std::exception& err) {
        return {{"isError",true},{"content",Json::array({{{"type","text"},{"text",err.what()}}})}};
    }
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
        if (!api.hasResource(uri)) return failure(id,-32002,"Unknown resource");
        try {
            auto text=encode(api.read(uri));
            return ok({{"contents",Json::array({{{"uri",uri},{"mimeType","application/json"},{"text",text}}})}});
        } catch(const std::exception& err) { return failure(id,-32603,err.what()); }
    }
    if (method!="tools/call") return failure(id,-32601,"Method not found");
    if (!p.contains("name") || !p.at("name").is_string()) return failure(id,-32602,"Missing tool name");
    const auto& name=p.at("name").get_ref<const std::string&>();
    if (!api.has(name)) return failure(id,-32602,"Unknown tool");
    return ok(toolResult(api,name,p.value("arguments",Json::object())));
}
} // namespace splat_mcp
