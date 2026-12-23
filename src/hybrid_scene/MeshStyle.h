#pragma once
#include "scene/SNTriangles.h"
#include "json/json.hpp"
#include <cmath>
#include <stdexcept>

namespace hybrid_scene {
// Style snapshots own no GPU buffers, even when the mesh uses a texture.
struct MeshStyle {
    glm::vec4 color;
    int mode;
    bool doubleSided,wireframe;
    float wireWidth;

    explicit MeshStyle(const SNTriangles& mesh)
        : color(mesh.material.color),mode(mesh.material.mode),doubleSided(mesh.material.doubleSided),
          wireframe(mesh.material.wireframe),wireWidth(mesh.material.wireWidth) {}

    nlohmann::json describe() const {
        return {{"mode",mode==MATERIAL_MODE_VERTEXCOLOR?"vertex":mode==MATERIAL_MODE_TEXTURED?"texture":
                       mode==MATERIAL_MODE_UVS?"uv":"color"},
                {"color",{color.r,color.g,color.b}},{"doubleSided",doubleSided},
                {"wireframe",wireframe},{"wireWidth",wireWidth}};
    }

    void patch(const SNTriangles& mesh,const nlohmann::json& p) {
        if (!p.is_object()) throw std::invalid_argument("Expected a mesh material.");
        if (p.contains("color")) {
            const auto& rgb=p.at("color");
            if (!rgb.is_array() || rgb.size()!=3) throw std::invalid_argument("Expected RGB.");
            for (int i=0;i<3;i++) {
                color[i]=rgb.at(i).get<float>();
                if (!(color[i]>=0 && color[i]<=1)) throw std::invalid_argument("Invalid RGB value.");
            }
            mode=MATERIAL_MODE_COLOR;
        }
        if (p.contains("mode")) {
            auto name=p.at("mode").get<std::string>();
            if (name=="color") mode=MATERIAL_MODE_COLOR;
            else if (name=="vertex" && mesh.data.colors) mode=MATERIAL_MODE_VERTEXCOLOR;
            else if (name=="uv" && mesh.data.uv) mode=MATERIAL_MODE_UVS;
            else if (name=="texture" && mesh.data.uv && mesh.material.texture.data) mode=MATERIAL_MODE_TEXTURED;
            else throw std::invalid_argument("Material mode unavailable. Check the mesh attributes.");
        }
        doubleSided=p.value("doubleSided",doubleSided);
        wireframe=p.value("wireframe",wireframe);
        wireWidth=p.value("wireWidth",wireWidth);
        if (!(wireWidth>=.5f && wireWidth<=8.f)) throw std::invalid_argument("Invalid wire width.");
    }

    void apply(SNTriangles& mesh) const {
        auto& material=mesh.material;
        material.color=color;
        material.mode=mode;
        material.doubleSided=doubleSided;
        material.wireframe=wireframe;
        material.wireWidth=wireWidth;
    }
};
} // namespace hybrid_scene
