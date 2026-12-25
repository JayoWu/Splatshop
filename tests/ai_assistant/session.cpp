#include "ai_assistant/Session.h"
#include <iostream>
#include <stdexcept>
#include <chrono>

using namespace std::chrono_literals;
using assistant::Json;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void reviewTests(Json request) {
    splat_editor::EditorApi api;
    Json schema={{"type","object"},{"properties",Json::object()},{"additionalProperties",true}};
    double yaw=0;
    int kept=0;
    auto camera=[&]() -> Json {
        return {{"target",{0,0,0}},{"pitch",0.0},{"radius",4},{"yaw",yaw},{"fovY",47}};
    };
    api.tool("editor_state","Scene",schema,[&](const Json&) -> Json {
        Json layer={{"id",5},{"kind","3dgs"},{"visible",true},{"selected",true},{"locked",false},{"loading",false}};
        return {{"camera",camera()},{"scene",{{"layers",Json::array({layer})}}}};
    },true);
    api.tool("camera_set","Camera",schema,[&](const Json& args) {
        yaw=args.at("yaw").get<double>();
        return camera();
    });
    api.tool("viewport_capture","View",schema,[&](const Json&) -> Json {
        return {{"_image",{{"type","image"},{"mimeType","image/jpeg"},{"data",yaw==0?"YWJj":"eHl6"}}}};
    },true);
    auto state=[](const Json&) -> Json {
        return {{"request",17},{"id",5},{"ready",true},{"previewSelected",20}};
    };
    api.tool("selector_preview","Preview",schema,state);
    api.tool("selector_state","State",schema,state,true);
    api.tool("selector_finish","Apply",schema,[](const Json&) -> Json {
        return {{"applied",true},{"sceneSelected",20}};
    });
    api.tool("selection_state","Counts",schema,[](const Json&) -> Json {
        return {{"selected",20},{"live",150}};
    },true);
    api.tool("selection_inspect","Check",schema,[&](const Json&) -> Json {
        return {{"id",5},{"selected",20},{"live",150},{"signature","mask-a"},{"projected",20},
                {"rect",{.2,.2,.7,.7}},{"coverage",.1},{"camera",camera()}};
    },true);
    api.tool("selection_keep","Keep",schema,[&](const Json& p) -> Json {
        check(yaw==0 && p.at("expectedSignature")=="mask-a","Unreviewed edit");
        ++kept;
        return {{"selected",20},{"live",20},{"deleted",130}};
    },false,true);
    request["toolMode"]="auto";
    request["action"]="chat";
    assistant::Session s(api);
    for (int mode : {0,1,2}) {
        s.clear();
        s.transcript.push_back({"user",mode==2 ? "选中这个车，把周围环境删掉" :
                                               "选中这个车，把周围环境删掉（拒绝第二视角）"});
        s.start(request);
        bool rotated=false;
        auto deadline=std::chrono::steady_clock::now()+10s;
        while (s.busy()) {
            check(std::chrono::steady_clock::now()<deadline,"Timed out at "+s.status);
            if (s.needsApproval()) {
                const auto& event=s.proposal();
                if (event.at("name")=="camera_set")
                    check(event.value("temporaryCamera",false),"Unexpected permanent camera move");
                if (event.at("name")=="viewport_capture" && yaw!=0) {
                    rotated=true;
                    if (mode==0) {s.cancel(); break;}
                    s.decide(mode==2);
                } else s.decide(true);
            }
            s.poll();
            std::this_thread::sleep_for(3ms);
        }
        check(rotated && yaw==0 && kept==(mode==2?1:0),"Inspection camera or edit leaked: "+s.status);
        if (mode==2) check(s.transcript.back().text=="vision ok",s.status);
        if (mode==1) check(s.status.find("declined")!=std::string::npos,s.status);
    }
    s.disconnect();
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
    reviewTests(request);
    std::cout << "Streaming, consent, image delivery, orbit recovery and multiview review passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
