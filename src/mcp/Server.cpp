#include "Server.h"
#include <httplib.h>
#include <atomic>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

namespace splat_mcp {
using namespace std::chrono_literals;

std::string base64(const std::string& binary) { return httplib::detail::base64_encode(binary); }

struct Server::Impl {
    struct Call {
        Json request;
        std::promise<Json> result;
        std::atomic<bool> claimed{false};
    };
    httplib::Server http;
    std::thread thread;
    std::mutex mutex;
    std::deque<std::shared_ptr<Call>> pending;
    bool closed=false;

    void post(const httplib::Request& req, httplib::Response& res) {
        auto contentType=req.get_header_value("Content-Type");
        if (contentType.substr(0,contentType.find(';'))!="application/json") {
            res.status=415;
            return;
        }
        auto reply=[&](const Json& result) {
            if (result.is_null()) res.status=202;
            else res.set_content(encode(result),"application/json");
        };
        auto call=std::make_shared<Call>();
        try { call->request=parseMessage(req.body); }
        catch (const std::exception&) {
            res.status=400;
            reply(failure(nullptr,-32700,"Invalid or overly deep JSON"));
            return;
        }
        if (call->request.is_object() && !call->request.contains("id") &&
            call->request.contains("method") && call->request.at("method").is_string()) {
            res.status=202;
            return;
        }
        auto future=call->result.get_future();
        {
            std::lock_guard lock(mutex);
            if (closed || pending.size()>=16) { res.status=503; return; }
            pending.push_back(call);
        }
        // A timed-out request must not mutate the editor later. Once claimed,
        // wait for the real outcome instead of retrying an in-flight edit.
        if (future.wait_for(15s)!=std::future_status::ready && !call->claimed.exchange(true)) {
            res.status=503;
            return;
        }
        reply(future.get());
    }

    void shutdown() {
        {
            std::lock_guard lock(mutex);
            closed=true;
            for (auto& call:pending)
                if (!call->claimed.exchange(true))
                    call->result.set_value(failure(nullptr,-32000,"Editor is stopping"));
            pending.clear();
        }
        http.stop();
        if (thread.joinable()) thread.join();
    }
};

Server::Server()=default;
Server::~Server() { stop(); }

int Server::start(int port, const std::string& token) {
    if (impl) throw std::logic_error("MCP is already running");
    if (token.size()<32 || token.size()>256 || token.find_first_not_of(
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-._~+/=")!=std::string::npos)
        throw std::invalid_argument("Use a 32-256 character MCP token without whitespace");
    if (port<0 || port>65535) throw std::invalid_argument("Invalid MCP port");
    auto local=std::make_unique<Impl>();
    auto& http=local->http;
    http.new_task_queue=[] { return new httplib::ThreadPool(4,16); };
    http.set_payload_max_length(256*1024);
    http.set_keep_alive_max_count(1);
    http.set_read_timeout(3);
    http.set_write_timeout(5);
    if (!port) port=http.bind_to_any_port("127.0.0.1");
    else if (!http.bind_to_port("127.0.0.1",port)) port=-1;
    if (port<=0) throw std::runtime_error("Cannot bind local MCP port. Check SPLATSHOP_MCP_PORT.");
    auto host="127.0.0.1:"+std::to_string(port);
    auto authorize=[host,auth="Bearer "+token](const httplib::Request& req,httplib::Response& res) {
        // This endpoint serves local native clients only, never browser origins.
        if (req.has_header("Origin") || req.get_header_value("Host")!=host) res.status=403;
        else if (req.get_header_value("Authorization")!=auth) {
            res.status=401;
            res.set_header("WWW-Authenticate","Bearer");
        } else if (req.path!="/mcp") res.status=404;
        else if (req.method!="POST") { res.status=405; res.set_header("Allow","POST"); }
        else return true;
        return false;
    };
    http.set_pre_routing_handler([authorize](const auto& req,auto& res) {
        // Let httplib drain the bounded POST body before sending a rejection.
        // Closing a socket with unread data can reset it on Windows.
        if (req.method=="POST" && req.path=="/mcp") return httplib::Server::HandlerResponse::Unhandled;
        authorize(req,res);
        return httplib::Server::HandlerResponse::Handled;
    });
    http.Post("/mcp",[p=local.get(),authorize](const httplib::Request& req,httplib::Response& res) {
        if (authorize(req,res)) p->post(req,res);
    });
    local->thread=std::thread([p=local.get()]{ p->http.listen_after_bind(); });
    http.wait_until_ready();
    impl=std::move(local);
    handled=0;
    lastMethod.clear();
    return port;
}
void Server::stop() {
    if (impl) { impl->shutdown(); impl.reset(); }
}
bool Server::running() const { return impl && impl->http.is_running(); }

bool Server::poll(const Registry& registry) {
    if (!impl) return false;
    std::shared_ptr<Impl::Call> call;
    {
        std::lock_guard lock(impl->mutex);
        while (!impl->pending.empty()) {
            auto next=impl->pending.front();
            impl->pending.pop_front();
            if (!next->claimed.exchange(true)) { call=std::move(next); break; }
        }
    }
    if (!call) return false;
    auto& req=call->request;
    try {
        lastMethod="invalid request";
        if (req.is_object() && req.contains("method") && req.at("method").is_string()) {
            lastMethod=req.at("method").get<std::string>();
            if (lastMethod=="tools/call" && req.contains("params") && req.at("params").contains("name") &&
                req.at("params").at("name").is_string()) lastMethod=req.at("params").at("name").get<std::string>();
        }
        ++handled;
        call->result.set_value(registry.handle(req));
    } catch(const std::exception& err) {
        call->result.set_value(failure(req.is_object()?req.value("id",Json(nullptr)):Json(nullptr),-32603,err.what()));
    }
    return true;
}
} // namespace splat_mcp
