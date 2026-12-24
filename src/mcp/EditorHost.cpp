#include "SplatEditor.h"
#include "EditorHost.h"
#include "Server.h"
#include "editor/EditorRuntime.h"
#include "imgui.h"
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace splat_mcp {
namespace {
Server server;
std::string status;
int port=0;

std::string accessToken() {
    if (auto token=std::getenv("SPLATSHOP_MCP_TOKEN")) return token;
    // Each user pairs the stdio bridge and GUI once. Never store credentials
    // in a project, command line, HTTP URL, or diagnostic log.
    namespace fs=std::filesystem;
#ifdef _WIN32
    auto home=_wgetenv(L"LOCALAPPDATA");
#else
    auto home=std::getenv("HOME");
#endif
    if (!home || !*home) throw std::runtime_error("Set SPLATSHOP_MCP_TOKEN.");
#ifdef _WIN32
    auto file=fs::path(home)/"Splatshop"/"mcp.token";
#else
    auto file=fs::path(home)/".config"/"splatshop"/"mcp.token";
#endif
    if (!fs::exists(file)) {
        fs::create_directories(file.parent_path());
        std::random_device random;
        std::string key;
        for (int i=0; i<64; ++i) key+="0123456789abcdef"[random()&15];
#ifdef _WIN32
        auto out=_wfopen(file.c_str(),L"wbx");
#else
        const int fd=::open(file.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
        auto out=fd<0 ? nullptr : ::fdopen(fd,"wb");
#endif
        if (out) {
            auto count=std::fwrite(key.data(),1,key.size(),out);
            if (std::fclose(out)!=0 || count!=key.size()) throw std::runtime_error("Cannot save MCP token.");
        }
    }
    std::ifstream input(file);
    std::string token;
    if (!std::getline(input,token)) throw std::runtime_error("Cannot read MCP token. Set SPLATSHOP_MCP_TOKEN.");
    return token;
}
} // namespace

void printCatalog() {
    splat_editor::EditorRuntime catalog(nullptr);
    std::cout<<encode(Registry(catalog.api()).catalog())<<std::endl;
}

void start(SplatEditor& editor) {
    if (server.running()) return;
    try {
        int configured=45678;
        if (auto value=std::getenv("SPLATSHOP_MCP_PORT")) {
            auto end=value+std::char_traits<char>::length(value);
            auto result=std::from_chars(value,end,configured);
            if (result.ec!=std::errc() || result.ptr!=end || configured<1 || configured>65535)
                throw std::invalid_argument("Invalid SPLATSHOP_MCP_PORT.");
        }
        server.stop();
        port=server.start(configured,accessToken());
        status.clear();
        std::cerr<<"Splatshop MCP listening on http://127.0.0.1:"<<port<<"/mcp\n";
    } catch(const std::exception& err) {
        status=err.what();
        std::cerr<<"MCP: "<<status<<"\n";
    }
}
void poll(const splat_editor::EditorApi& api) { server.poll(Registry(api)); }
void stop() { server.stop(); }
void panel(SplatEditor& editor) {
    if (!ImGui::TreeNodeEx("MCP / Agent control",ImGuiTreeNodeFlags_DefaultOpen)) return;
    if (server.running()) {
        ImGui::TextColored({0.34f,0.91f,0.66f,1},"Listening on 127.0.0.1:%d/mcp",port);
        ImGui::Text("Requests: %u   Last: %.48s",server.handled,server.lastMethod.c_str());
        if (ImGui::Button("Stop MCP")) stop();
    } else {
        ImGui::TextWrapped("Allow local agents with a token to view the viewport and edit the scene.");
        if (ImGui::Button("Start local MCP")) start(editor);
        if (!status.empty()) ImGui::TextWrapped("%s",status.c_str());
    }
    if (ImGui::TreeNode("Editor jobs")) {
        const auto& api=editor.editorRuntime->api();
        static Json jobs;
        static std::string jobError;
        const bool refresh=ImGui::Button("Refresh jobs");
        if (refresh) jobError.clear();
        if (refresh || jobs.is_null() || ImGui::GetFrameCount()%20==0)
            jobs=api.invoke("job_list").at("jobs");
        if (!jobError.empty()) ImGui::TextWrapped("%s",jobError.c_str());
        if (jobs.empty()) ImGui::TextDisabled("No jobs in this session");
        for (const auto& job:jobs) {
            int id=job.at("id");
            const auto& state=job.at("status").get_ref<const std::string&>();
            ImGui::PushID(id);
            ImGui::Text("#%d  %s  /  %s",id,job.at("name").get_ref<const std::string&>().c_str(),state.c_str());
            if (state=="running" || state=="cancelling") {
                ImGui::ProgressBar(job.at("progress").get<float>(),{-1,0},job.at("phase").get_ref<const std::string&>().c_str());
                if (state=="running" && ImGui::SmallButton("Cancel job")) {
                    try {
                        api.invoke("job_cancel",{{"id",id}});
                        jobError.clear();
                    } catch (const std::exception& err) { jobError=err.what(); }
                }
            }
            if (state=="failed") ImGui::TextWrapped("%s",job.at("message").get_ref<const std::string&>().c_str());
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    ImGui::TreePop();
}
} // namespace splat_mcp
