#include "Messages.h"
#include <cstdint>
#include <stdexcept>

namespace splat_codec {
std::string base64(const std::string& binary) {
    static constexpr char digits[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(4*((binary.size()+2)/3));
    std::uint32_t buffer=0;
    unsigned bits=0;
    for (unsigned char byte : binary) {
        buffer=(buffer<<8)|byte;
        bits+=8;
        while (bits>=6) {
            bits-=6;
            out.push_back(digits[(buffer>>bits)&63]);
        }
    }
    if (bits) out.push_back(digits[(buffer<<(6-bits))&63]);
    while (out.size()%4) out.push_back('=');
    return out;
}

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

} // namespace splat_codec
