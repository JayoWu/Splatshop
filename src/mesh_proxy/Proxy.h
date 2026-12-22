#pragma once
#include "Deformation.h"
#include <vector>
#include <filesystem>

namespace mesh_proxy {
struct Mesh {
    std::vector<vec3> vertices;
    std::vector<uvec3> faces;
    vec3 center{};
    float span = 0;
};
struct Settings {
    int resolution = 64;
    float threshold = 0.35f;
};
struct Edit {
    int axis = 0;
    float bend = 0, twist = 0, wave = 0, stretch = 0;
    int handle = -1;
    vec3 translation{0};
    float radius = 0.25f;
    bool alternatePlane = false;
    bool active() const;
};
Mesh extract(const std::vector<Splat>& input, Settings settings);
std::vector<Binding> bindControls(const std::vector<Splat>& input, const Mesh& mesh);
std::vector<vec3> editMesh(const Mesh& mesh, const Edit& edit);
void exportObj(const std::filesystem::path& path, const Mesh& mesh, const std::vector<vec3>& positions);
std::vector<vec3> importObj(const std::filesystem::path& path, const Mesh& mesh);
struct Light {
    vec3 direction{0.4f,-0.5f,1};
    vec3 color{1,0.92f,0.77f};
    float ambient = 0.48f;
    float strength = 0;
    bool shadows = true;
    bool cast = false;
};
struct ShadowMap {
    mat3 transform{1};
    vec3 offset{0};
    std::vector<float> depth;
};
std::vector<vec3> illumination(const Mesh& mesh, const std::vector<vec3>& positions,
                               const Light& light, ShadowMap* shadow = nullptr);
} // namespace mesh_proxy
