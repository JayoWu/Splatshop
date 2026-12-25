#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "hybrid_scene/SceneImport.h"
#include "hybrid_scene/MeshStyle.h"

namespace splat_editor {
void hybridTools(EditorApi& r,SplatEditor* e) {
    auto id=integer(0,INT_MAX);
    r.tool("scene_import_gltf","Import a .gltf or .glb below SPLATSHOP_MCP_ASSET_ROOT. "
        "Relative buffers and textures must stay under that root. Adds one layer per triangle primitive as one undo step.",
        object({{"path",{{"type","string"}}}},{"path"}),[e](const Json& p){
            requireEditableScene(*e);
            auto root=assetRoot();
            auto file=assetPath(p.at("path").get<std::string>(),root,true);
            auto layers=readSceneLayers(file,root);
            auto previous=e->getSelectedNode();
            auto add=[e,layers] {
                auto& children=e->scene.world->children;
                children.insert(children.end(),layers.begin(),layers.end());
                e->scene.updateTransformations();
                e->setSelectedNode(layers.front().get());
            };
            add();
            e->addAction({.undo=[e,layers,previous] {
                for (auto& layer:layers) e->scene.world->remove(layer.get());
                e->setSelectedNode(previous.get());
            },.redo=add});
            auto result=sceneState(*e);
            result["imported"]=Json::array();
            for (auto& layer:layers) result["imported"].push_back(layer->ID);
            return result;
        });
    r.tool("pointcloud_settings","Set point diameter in native pixels on an unlocked point-cloud layer. Undoable.",
        object({{"id",id},{"pixelSize",integer(1,16)}},{"id","pixelSize"}),[e](const Json& p){
            requireEditableScene(*e);
            auto node=std::dynamic_pointer_cast<SNPoints>(layerById(*e,p));
            if (!node || node->locked) throw std::invalid_argument("Choose an unlocked point-cloud layer.");
            int before=node->manager.data.pixelSize,after=p.at("pixelSize");
            if (before!=after) {
                auto apply=[node,after]{node->manager.data.pixelSize=after;};
                apply();
                e->addAction({.undo=[node,before]{node->manager.data.pixelSize=before;},.redo=apply});
            }
            return layerState(*node);
        });
    r.tool("mesh_settings","Patch an unlocked mesh's material or draw edges only. RGB in [0,1] selects flat color. "
        "Vertex, texture and UV modes require corresponding mesh data. wireWidth is the inward edge width in pixels. Undoable.",
        object({{"id",id},{"mode",oneOf({"color","vertex","texture","uv"})},{"color",xyz(0,1)},
                {"wireframe",boolean()},{"wireWidth",num(.5,8)},{"doubleSided",boolean()}},{"id"}),[e](const Json& p){
            requireEditableScene(*e);
            auto node=std::dynamic_pointer_cast<SNTriangles>(layerById(*e,p));
            if (!node || node->locked) throw std::invalid_argument("Choose an unlocked mesh layer.");
            if (p.size()==1) throw std::invalid_argument("Specify a material or wireframe setting.");
            if (p.contains("color") && p.value("mode","color")!="color")
                throw std::invalid_argument("RGB requires color mode.");
            hybrid_scene::MeshStyle before(*node),after=before;
            after.patch(*node,p);
            if (before.describe()!=after.describe()) {
                after.apply(*node);
                e->addAction({.undo=[node,before]{before.apply(*node);},.redo=[node,after]{after.apply(*node);}});
            }
            return layerState(*node);
        });
}
} // namespace splat_editor
