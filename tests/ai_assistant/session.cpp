#include "ai_assistant/Session.h"
#include <iostream>
#include <stdexcept>
#include <chrono>

using namespace std::chrono_literals;
using assistant::Json;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

int main(int argc, char** argv) try {
    check(argc == 2, "Expected a loopback model URL");
    int reads = 0, edits = 0, captures = 0;
    splat_editor::EditorApi tools;
    Json schema = {{"type","object"},{"properties",Json::object()},{"additionalProperties",false}};
    tools.tool("editor_state","Read layers",schema,[&](const Json&) {
        ++reads;
        return Json{{"layers",7}};
    },true);
    tools.tool("render_set","Hide grid",schema,[&](const Json&) {
        ++edits;
        return Json{{"grid",false}};
    });
    tools.tool("viewport_capture","Get image",schema,[&](const Json&) {
        ++captures;
        return Json{{"_image",{{"type","image"},{"mimeType","image/jpeg"},{"data","YWJj"}}}};
    },true);
    tools.tool("depth_capture","Get depth PNG",schema,[&](const Json&) {
        ++captures;
        return Json{{"_image",{{"type","image"},{"mimeType","image/png"},{"data","ZGVm"}}}};
    },true);
    for (auto name : {"layer_merge","layer_lock","scene_save","scene_export","selection_state","camera_set"})
        tools.tool(name,"Unrelated tool",schema,[](const Json&)->Json {
            throw std::runtime_error("Unrelated tool executed");
        });
    int batches=0;
    auto batchSchema=schema;
    batchSchema["additionalProperties"]=true;
    tools.tool("editor_transaction","Batch edits",batchSchema,[&](const Json& args) {
        check(args.at("commands").size()==2,"Missing batch command");
        ++batches;
        return Json{{"changed",true}};
    },false,true);
    assistant::Session s(tools);
    auto wait = [&] {
        auto deadline = std::chrono::steady_clock::now() + 8s;
        while (s.busy() && !s.needsApproval()) {
            check(std::chrono::steady_clock::now() < deadline, "Timed out at " + s.status);
            s.poll();
            std::this_thread::sleep_for(5ms);
        }
    };
    Json request = {{"provider","custom"},{"base",argv[1]},{"model","fixture"},{"key","fixture-only"},
                    {"action","connect"}};
    s.start(request);
    wait();
    check(s.models == std::vector<std::string>{"fixture"}, s.status);
    for (auto mode : {"decline","stop","accept"}) {
        s.transcript.push_back({"user",mode});
        request["action"] = "chat";
        s.start(request);
        wait();
        check(s.needsApproval() && s.proposal().at("name") == "render_set" && !edits, s.status);
        if (std::string(mode) == "stop") {
            s.cancel();
            s.poll();
            check(!s.busy() && !s.needsApproval() && !edits, "Stopped call executed");
        } else if (std::string(mode) == "decline") {
            s.decide(false);
            wait();
            check(!edits && !s.busy() && s.status.find("declined") != std::string::npos, s.status);
        } else {
            s.decide(true);
            wait();
            check(s.needsApproval() && s.proposal().at("name") == "viewport_capture", s.status);
            check(edits == 1 && !captures && !s.hideForCapture(), "Premature image capture");
            s.decide(true);
            check(s.hideForCapture(), "Assistant must be hidden during capture");
            wait();
            check(s.needsApproval() && s.proposal().at("name") == "depth_capture" && captures==1,
                  "Depth sharing requires its own consent");
            s.decide(true);
            check(s.hideForCapture(), "Assistant must be hidden during depth capture");
            wait();
            check(!s.busy() && captures == 2 && reads == 3 && s.transcript.back().text == "success", s.status);
        }
    }
    for (auto mode : {"chat","all"}) {
        request["toolMode"] = mode;
        s.transcript.push_back({"user",mode});
        s.start(request);
        wait();
        check(!s.busy() && s.transcript.back().text == "mode ok", s.status);
    }
    check(edits == 1 && captures == 2 && reads == 3, "Tool mode leaked an operation");
    auto ask = [&](const std::string& text) {
        s.transcript.push_back({"user",text});
        s.start(request);
    };
    for (bool allow : {false,true}) {
        s.clear();
        ask("batch");
        wait();
        check(!batches && s.needsApproval() && s.proposal().at("name")=="editor_transaction"
              && s.proposal().at("arguments").at("commands").size()==2, "Missing batch consent");
        s.decide(allow);
        wait();
        check(!s.busy() && batches==int(allow), "Batch consent ignored");
        if (allow) check(s.transcript.back().text=="batch ok",s.status);
    }
    auto waitChunk = [&](const std::string& expected) {
        auto deadline = std::chrono::steady_clock::now() + 5s;
        while (s.busy() && s.streaming.empty() && std::chrono::steady_clock::now() < deadline) {
            s.poll();
            std::this_thread::sleep_for(3ms);
        }
        check(s.streaming == expected && s.busy(), "Missing live text: " + s.status);
    };
    s.clear();
    ask("first");
    waitChunk("first");
    check(s.transcript.size() == 1, "Provisional text entered history");
    wait();
    check(s.streaming.empty() && s.transcript.size() == 2 && s.transcript.back().text == "first reply", s.status);
    ask("second");
    wait();
    check(s.transcript.back().text == "second reply", "Connection was not reused: " + s.status);
    ask("cut");
    wait();
    check(s.transcript.back().role == "error" && s.transcript[s.transcript.size()-2].role == "partial",
          "Unexpected EOF accepted as a complete answer");
    ask("recovered");
    wait();
    check(s.transcript.back().text == "recovered reply", s.status);
    ask("cancel-stream");
    waitChunk("cancel-stream");
    s.cancel();
    check(!s.busy() && s.streaming.empty() && s.transcript.back().role == "partial", "Stop lost provisional text");
    s.clear();
    ask("fresh");
    wait();
    check(s.transcript.size() == 2 && s.transcript.back().text == "fresh reply", s.status);
    s.disconnect();
    std::cout << "Streaming, reuse, reset, consent, cancellation and image delivery passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
