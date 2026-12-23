#pragma once
#include "Proxy.h"

struct SplatEditor;
struct SNSplats;

namespace mesh_proxy {
// Optional, reproducible scene setup and framebuffer captures. No test model is bundled.
struct Demo {
    glm::mat4 world{1};
    vec3 lo{},hi{},target{};
    struct Box { vec3 min,max; };
    std::vector<Box> extra;
    float yaw=0, pitch=0, radius=1;
    float fixedMs=0;
    Edit edit;
    Light light;
    Settings settings;
    std::filesystem::path directory;
    int stage=-2;
    int warmup=0;
    bool interactiveBox=false;

    explicit Demo(const std::filesystem::path& recipe);
    void setup(SplatEditor& editor,SNSplats& source);
    bool includes(vec3 p) const;
    void capture(SplatEditor& editor,const char* name);
    void finish(const SNSplats& source,const SNSplats& preview,const std::vector<Splat>& splats,
                double extraction,double binding,float litMs);
    void verify(const SNSplats& source,const SNSplats& preview,const Mesh& mesh,
                const std::vector<vec3>& current,const std::vector<Splat>& splats,
                const std::vector<Binding>& binding);
};
} // namespace mesh_proxy
