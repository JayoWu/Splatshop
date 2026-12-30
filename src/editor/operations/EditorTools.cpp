#include "SplatEditor.h"
#include "ImageLoader.h"
#include "hybrid_scene/SceneImport.h"
#include "hybrid_scene/MeshStyle.h"
#include "tsog/TsogSceneNode.h"
#include "mesh_proxy/Control.h"
#include "editor/queries/InversphereFit.h"
#include "editor/queries/SceneState.h"
#include "editor/EditorAccess.h"
#include "editor/Transaction.h"
#include "render/RenderBackendRegistry.h"
#include <limits>


namespace splat_editor {
void ensureFree(SplatEditor& e) {
    auto phase=e.meshProxy.inspect().phase;
    if (phase!="closed" && phase!="idle") throw std::runtime_error("Finish Mesh Proxy first.");
    if (e.cameraStudio->inspect().recording) throw std::runtime_error("Recording in progress.");
}

std::filesystem::path assetRoot() {
    namespace fs=std::filesystem;
#ifdef _WIN32
    auto directory=_wgetenv(L"SPLATSHOP_MCP_ASSET_ROOT");
#else
    auto directory=std::getenv("SPLATSHOP_MCP_ASSET_ROOT");
#endif
    if (!directory || !*directory) throw std::runtime_error("Import disabled. Set SPLATSHOP_MCP_ASSET_ROOT before starting the editor.");
    return fs::canonical(directory);
}

std::filesystem::path assetPath(const std::string& input,const std::filesystem::path& root,bool gltf) {
    auto relative=fs::u8path(input);
    if (relative.has_root_path() || input.find(':')!=std::string::npos)
        throw std::invalid_argument("Use a path relative to the configured asset root.");
    auto file=fs::canonical(root/relative);
    auto rel=file.lexically_relative(root);
    if (rel.empty() || *rel.begin()==".." || !fs::is_regular_file(file))
        throw std::invalid_argument("Expected an asset inside the configured root.");
    auto ext=file.extension().string();
    if (gltf) {
        if (!iEndsWith(ext,".gltf") && !iEndsWith(ext,".glb"))
            throw std::invalid_argument("Expected a .gltf or .glb file.");
    } else if (!iEndsWith(ext,".ply") && !iEndsWith(ext,".tsog") && !iEndsWith(ext,".obj"))
        throw std::invalid_argument("Import supports self-contained PLY, OBJ and TSOG assets.");
    return file;
}

void requireEditableScene(SplatEditor& e) {
    ensureFree(e);
    if (e.ovr->isActive() || e.cameraStudio->isOpen())
        throw std::runtime_error("Close Camera Studio and use desktop mode first.");
    if (e.state.currentAction)
        throw std::runtime_error("Finish the active editing tool or apply/cancel the selector preview first.");
}

void setLayerTransform(SplatEditor& e, const std::shared_ptr<SceneNode>& node, const mat4& m) {
    if (node->locked) throw std::runtime_error("Layer is locked.");
    if (std::abs(glm::determinant(mat3(m)))<1e-12f)
        throw std::invalid_argument("Transform is singular.");
    auto apply=[&e,node](const mat4& value) {
        node->transform=value;
        e.scene.updateTransformations();
        if (auto s=std::dynamic_pointer_cast<SNSplats>(node)) {
            s->dmng.data.transform=s->transform_global;
            if (s->dmng.data.count) e.updateBoundingBox(s.get());
        }
    };
    auto old=node->transform;
    if (old==m) return;
    apply(m);
    e.addAction({.undo=[apply,old]{apply(old);},.redo=[apply,m]{apply(m);}});
}

void registerEditorTools(EditorApi& r,SplatEditor* e) {
    r.resource("splatshop://scene/state","Layer IDs, bounds, loading, TSOG playback and history.",[e](const Json&){return sceneState(*e);});
    r.resource("splatshop://camera/state","Viewport orbit and Camera Studio timeline.",[e](const Json&){return cameraState(*e);});
    r.resource("splatshop://render/state","Viewport, active renderer, backend capabilities and resolution limits.",[e](const Json&){return renderState(*e);});
    r.tool("editor_state","Inspect scene, camera, render settings, history and Mesh Proxy phase. Wait for loading=false before editing.",
        object(),[e](const Json&)->Json{
            return {{"scene",sceneState(*e)},{"camera",cameraState(*e)},{"render",renderState(*e)}};
        },true);
    const auto id=integer(0,2147483647);
    r.tool("scene_import","Append and select a PLY, OBJ or TSOG from SPLATSHOP_MCP_ASSET_ROOT. Use relative paths. Poll editor_state for loading=false, then camera_set with frameLayer.",
        object({{"path",{{"type","string"}}}},{"path"}),[e](const Json& p){
            ensureFree(*e);
            importSceneAsset(*e,assetPath(p.at("path").get<std::string>(),assetRoot(),false));
            return sceneState(*e);
        });
    r.tool("layer_set","Select a layer, change visibility, or replace its local affine transform (3 rows of 4 numbers, last column is translation). Transform changes are undoable.",
        object({{"id",id},{"select",boolean()},{"visible",boolean()},
            {"transform",arrayOf(arrayOf(num(-1e8,1e8),4,4),3,3)}},{"id"}),[e](const Json& p){
            ensureFree(*e);
            auto node=layerById(*e,p);
            if (p.contains("transform")) {
                if (node->locked) throw std::runtime_error("Layer is locked.");
                glm::mat4 m(1);
                for (int i=0;i<3;++i) for(int j=0;j<4;++j)
                    m[j][i]=p.at("transform")[i][j].get<float>();
                setLayerTransform(*e,node,m);
            }
            if (p.value("select",false)) e->setSelectedNode(node.get());
            node->visible=p.value("visible",node->visible);
            return layerState(*node);
        });
    r.tool("history_step","Undo or redo one action. For undo, expectedEditId requires that exact accepted review at the history tip.",
        object({{"action",oneOf({"undo","redo"})},{"expectedEditId",integer(1,2147483647)}},{"action"}),[e](const Json& p){
            ensureFree(*e);
            if (p.contains("expectedEditId")) {
                if (p.at("action")!="undo") throw std::invalid_argument("expectedEditId applies only to undo.");
                undoReviewedEdit(*e,p.at("expectedEditId").get<int>());
            } else if (p.at("action")=="undo") e->undo(); else e->redo();
            return sceneState(*e);
        },false,true);
    r.tool("tsog_playback","Seek in seconds or control playback, rate and looping of a TSOG layer by id.",
        object({{"id",id},{"seconds",num(0,1e9)},{"playing",boolean()},{"loop",boolean()},{"rate",num(0.25,4)}},{"id"}),
        [e](const Json& args){
            auto clip=std::dynamic_pointer_cast<TsogSceneNode>(layerById(*e,args));
            if (!clip) throw std::invalid_argument("Expected a TSOG layer.");
            auto& p=clip->playback;
            auto time=args.value("seconds",p.seconds());
            if (time>p.duration()) throw std::invalid_argument("Time exceeds clip duration.");
            p.seek(time);
            p.setLoop(args.value("loop",p.loop()));
            p.setRate(args.value("rate",p.rate()));
            if (args.contains("playing")) p.setPlaying(args.at("playing").get<bool>());
            return clipState(*clip);
        });
    r.tool("camera_set","Frame a loaded layer by id or patch the orbit camera. Yaw and pitch are radians. Explicit values override framing.",
        object({{"frameLayer",id},{"target",xyz()},{"radius",num(0.0001,1e9)},
            {"yaw",num(-1e4,1e4)},{"pitch",num(-1e4,1e4)}}),[e](const Json& p){
            auto& c=*Runtime::controls;
            if (p.contains("frameLayer")) {
                auto layer=layerById(*e,{{"id",p.at("frameLayer")}});
                auto bounds=layer->getBoundingBox();
                if (bounds.isDefault()) throw std::runtime_error("Layer bounds unavailable.");
                c.focus(bounds.min,bounds.max);
                c.radius=std::max(0.1,c.radius);
            }
            // OrbitControls stores a double-precision target. Rounding it through
            // vec3 on restoration changes a panned camera between review frames.
            if (p.contains("target")) {
                const auto& t=p.at("target");
                c.target=glm::dvec3(t.at(0).get<double>(),t.at(1).get<double>(),t.at(2).get<double>());
            }
            c.radius=p.value("radius",c.radius);
            c.yaw=p.value("yaw",c.yaw);
            c.pitch=p.value("pitch",c.pitch);
            return cameraState(*e);
        });
    r.tool("camera_studio","Open or close Camera Studio, add the current main view as a keyframe, play, pause or seek the preview timeline in seconds.",
        object({{"action",oneOf({"open","close","add","play","pause","seek"})},{"seconds",num(0,1e7)}},{"action"}),
        [e](const Json& p){
            auto& studio=*e->cameraStudio;
            auto s=studio.inspect();
            auto action=p.at("action");
            if (s.recording) throw std::runtime_error("Recording in progress.");
            if (action=="open") {
                ensureFree(*e);
                if (!s.open) studio.open();
                if (!studio.isOpen()) throw std::runtime_error("Cannot open Camera Studio in this view.");
            } else if (action=="close") studio.close();
            else if (action=="add") studio.addCurrentCamera();
            else {
                if (action=="seek" && !p.contains("seconds")) throw std::invalid_argument("Specify seconds.");
                studio.setPlayback(action=="play",p.value("seconds",s.seconds));
            }
            return cameraState(*e);
        });
    auto rendererIds=Json::array();
    for (const auto& backend:splat_render::backends) rendererIds.push_back(backend.id);
    const auto inversion=object({{"style",oneOf({"natural","glass","crystal"})},{"autoFit",boolean()},
                                 {"center",xyz()},{"radius",num(std::numeric_limits<float>::min(),1e9)},
                                 {"farDistance",num(0,1e9)},{"compression",num(0,1e9)},
                                 {"amount",num(0,1)},{"glass",num(0,1)},
                                 {"floaterFilter",num(0,1)},{"stretchLimit",num(0,1)},
                                 {"ior",num(1,2)},{"dispersion",num(0,1)},
                                 {"selectionOnly",boolean()},{"environment",oneOf({"studio","dark"})}});
    r.tool("render_set","Choose a Gaussian renderer, grid, axes and splat size. See editor_state.render.backends. "
        "Patch inversphere independently or set renderer=inversphere. Natural (default) folds the scene, glass "
        "inverts the exterior into a shell, crystal keeps interior splats in place with refraction. "
        "Crystal selectionOnly hides unselected splats without deleting them. "
        "Use autoFit=true for selected splats or otherwise visible Gaussians. Omit center, radius and farDistance "
        "when fitting. Manual world-space radius>0, farDistance=0 for infinity or greater than radius. "
        "Camera and source layers stay unchanged.",
        object({{"renderer",oneOf(rendererIds)},{"grid",boolean()},
               {"axes",boolean()},{"splatSize",num(0.01,10)},{"inversphere",inversion}}),[e](const Json& p){
            auto& s=e->settings;
            if (e->cameraStudio->inspect().recording) throw std::runtime_error("Recording in progress.");
            // Resolve partial patches before changing the backend or any of its dependent modes.
            auto next=s.inversphere;
            if (p.contains("inversphere")) {
                const auto& patch=p.at("inversphere");
                const bool autoFit=patch.value("autoFit",false);
                if (autoFit && (patch.contains("center") || patch.contains("radius") || patch.contains("farDistance")))
                    throw std::invalid_argument("Omit center, radius and farDistance when using autoFit.");
                if (patch.contains("style")) {
                    const auto& style=patch.at("style");
                    next.style=style=="natural"?INVERSPHERE_NATURAL:
                               style=="glass"?INVERSPHERE_GLASS:INVERSPHERE_CRYSTAL;
                }
                if (patch.contains("center")) {
                    const auto center=readVec(patch.at("center"));
                    next.centerX=center.x;
                    next.centerY=center.y;
                    next.centerZ=center.z;
                }
                next.radius=patch.value("radius",next.radius);
                const double farDistance=patch.value("farDistance",double(next.farDistance));
                next.farDistance=float(farDistance);
                next.compression=patch.value("compression",next.compression);
                next.amount=patch.value("amount",next.amount);
                next.glass=patch.value("glass",next.glass);
                next.floaterFilter=patch.value("floaterFilter",next.floaterFilter);
                next.stretchLimit=patch.value("stretchLimit",next.stretchLimit);
                next.ior=patch.value("ior",next.ior);
                next.dispersion=patch.value("dispersion",next.dispersion);
                next.selectionOnly=patch.value("selectionOnly",next.selectionOnly);
                if (patch.contains("environment")) next.environment=patch.at("environment")=="studio"?0:1;
                if (autoFit) {
                    requireEditableScene(*e);
                    next=fitInversphere(*e,next);
                }
                if (!(next.radius>0 && next.radius<=1e9f))
                    throw std::invalid_argument("Inversphere radius must be positive and at most 1e9.");
                if ((!autoFit && farDistance>0 && next.farDistance==0) ||
                    !(next.farDistance==0 || (next.farDistance>next.radius && next.farDistance<=1e9f)))
                    throw std::invalid_argument("Inversphere farDistance must be 0 (infinite) or greater than radius.");
            }
            if (p.contains("renderer")) setRenderer(*e,p.at("renderer").get<std::string>());
            s.inversphere=next;
            s.showGrid=p.value("grid",s.showGrid);
            s.showAxes=p.value("axes",s.showAxes);
            s.splatSize=p.value("splatSize",s.splatSize);
            return renderState(*e);
        });
    r.tool("viewport_capture","Return the last rendered editor viewport including overlays as an in-memory JPEG. Does not capture the desktop.",
        object({{"maxSide",integer(160,1920)}}),[](const Json& p){return capture(p.value("maxSide",1100));},true);
    editTools(r,e);
    projectTools(r,e);
    experimentTools(r,e);
    hybridTools(r,e);
    renderTools(r,e);
    depthTool(r,e);
    selectionTools(r,e);
    cameraTools(r,e);
    proxyTools(r,e);
#ifdef SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR
    selectorTools(r,e);
#endif
}
} // namespace splat_editor
