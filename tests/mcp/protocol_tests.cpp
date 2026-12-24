#include "mcp/Server.h"
#include <httplib.h>
#include <future>
#include <iostream>
using namespace splat_mcp;
using namespace std::chrono_literals;

void check(bool value,const char* what) { if (!value) throw std::runtime_error(what); }

int main() try {
    splat_editor::EditorApi api;
    Registry r(api);
    int count=0;
    const auto mainThread=std::this_thread::get_id();
    api.tool("change","test",{{"type","object"},{"required",{"x"}},
        {"properties",{{"x",{{"type","number"},{"minimum",1},{"maximum",2}}}}}},
        [&](const Json&)->Json {
            check(std::this_thread::get_id()==mainThread,"wrong thread");
            return {{"counter",++count}};
        });
    api.resource("splatshop://test/state","test",[&](const Json&)->Json {return {{"count",count}};});
    api.validate("change",{{"x",1}});
    check(api.read("splatshop://test/state").at("count")==0,"preflight executed a command");
    check(std::async(std::launch::async,[&] {
        try { api.invoke("change",{{"x",1}}); return false; }
        catch (const std::logic_error&) {}
        try { api.read("splatshop://test/state"); return false; }
        catch (const std::logic_error&) {}
        return true;
    }).get() && count==0,"editor state accessed from a foreign thread");
    auto req=[](std::string method,Json p=Json::object())->Json {
        return {{"jsonrpc","2.0"},{"id","test"},{"method",method},{"params",p}};
    };
    check(r.handle(req("initialize",{{"protocolVersion","2025-06-18"}}))["result"]["protocolVersion"]=="2025-06-18","negotiation");
    check(r.handle(req("tools/list"))["result"]["tools"].size()==1,"tool discovery");
    check(r.handle(req("resources/list"))["result"]["resources"].size()==1,"resource discovery");
    check(r.handle(req("unknown"))["error"]["code"]==-32601,"unknown method");
    check(r.handle(req("resources/read",{{"uri","missing"}}))["error"]["code"]==-32002,"unknown resource");
    check(r.handle(req("tools/call",{{"name","missing"}}))["error"]["code"]==-32602,"unknown tool");
    auto call=req("tools/call",{{"name","change"},{"arguments",{{"x",1}}}});
    for (Json input:std::vector<Json>{Json::object(),{{"x",0}},{{"x",3}},{{"x","1"}},{{"x",1},{"y",1}}}) {
        auto bad=call;
        bad["params"]["arguments"]=input;
        check(r.handle(bad)["result"]["isError"]==true,"invalid argument");
    }
    auto notification=call;
    notification.erase("id");
    check(r.handle(notification).is_null() && count==0,"notification must not execute");
    Server s;
    std::string token(40,'x');
    auto port=s.start(0,token);
    auto worker=std::async(std::launch::async,[&]{
        httplib::Client c("127.0.0.1",port);
        c.set_read_timeout(4);
        auto post=[&](Json data,int status) {
            auto result=c.Post("/mcp",data.dump(),"application/json");
            if (!result || result->status!=status)
                throw std::runtime_error("Expected HTTP "+std::to_string(status)+", got "+
                    (result ? std::to_string(result->status) : httplib::to_string(result.error())));
            return result->body;
        };
        post(call,401);
        c.set_bearer_token_auth(token);
        c.set_default_headers({{"Origin","https://example.org"}});
        post(call,403);
        c.set_default_headers({});
        auto get=c.Get("/mcp");
        check(get && get->status==405,"unsupported SSE");
        post(notification,202);
        auto bad=c.Post("/mcp","{","application/json");
        check(bad && bad->status==400,"malformed request");
        auto response=parseMessage(post(call,200));
        check(response["id"]=="test" && response["result"]["structuredContent"]["counter"]==1,"tool result");
        auto read=parseMessage(post(req("resources/read",{{"uri","splatshop://test/state"}}),200));
        check(read["result"]["contents"][0]["text"]==R"({"count":1})","resource result");
    });
    while(worker.wait_for(1ms)!=std::future_status::ready) s.poll(r);
    worker.get();
    check(count==1,"one mutation");
    s.stop();
    check(!s.running(),"shutdown");
    s.start(0,token);
    s.stop();
    std::cout<<"MCP validation, authorization, main-thread dispatch and restart passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<"\n";
    return 1;
}
