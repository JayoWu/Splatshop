#include "SplatEditor.h"
#include "ImageLoader.h"
#include "hybrid_scene/SceneImport.h"
#include "hybrid_scene/MeshStyle.h"
#include "tsog/TsogSceneNode.h"
#include "mesh_proxy/Control.h"
#include "Server.h"
#include "EditorAccess.h"


namespace splat_mcp {
Json clipState(TsogSceneNode& c) {
    auto& p=c.playback;
    return {{"playing",p.playing()},{"seconds",p.seconds()},{"duration",p.duration()},
        {"frame",p.frame()},{"frames",p.frames()},{"rate",p.rate()},{"loop",p.loop()}};
}

Json layerState(SceneNode& node) {
    Json layer={{"id",node.ID},{"name",node.name},{"visible",node.visible},
                {"locked",node.locked},{"selected",node.selected},{"loading",false}};
    if (auto s=dynamic_cast<SNSplats*>(&node)) {
        layer["kind"]="3dgs";
        layer["loading"]=bool(s->splats);
        layer["count"]=s->dmng.data.count;
        layer["shDegree"]=s->dmng.data.shDegree;
    } else if (auto c=dynamic_cast<TsogSceneNode*>(&node)) {
        layer["kind"]="tsog";
        layer["playback"]=clipState(*c);
        layer["count"]=c->renderView().dmng.data.count;
    } else if (auto p=dynamic_cast<SNPoints*>(&node)) {
        layer["kind"]="points";
        layer["count"]=p->points->numPoints;
        layer["pixelSize"]=p->manager.data.pixelSize;
    } else if (auto m=dynamic_cast<SNTriangles*>(&node)) {
        layer["kind"]="mesh";
        layer["count"]=m->data.count;
        layer["material"]=hybrid_scene::MeshStyle(*m).describe();
        layer["hasColors"]=m->data.colors!=nullptr;
        layer["hasUV"]=m->data.uv!=nullptr;
        layer["hasTexture"]=m->material.texture.data!=nullptr;
    } else layer["kind"]="group";
    auto bounds=node.getBoundingBox();
    if (!bounds.isDefault()) layer["bounds"]={{"min",vec(bounds.min)},{"max",vec(bounds.max)}};
    auto rows=Json::array();
    for (int i=0;i<3;++i) rows.push_back({node.transform[0][i],node.transform[1][i],
                                         node.transform[2][i],node.transform[3][i]});
    layer["transform"]=rows;
    return layer;
}

Json sceneState(SplatEditor& e) {
    auto layers=Json::array();
    for (auto& node:e.scene.world->children) if (!node->hidden) layers.push_back(layerState(*node));
    return {{"layers",layers},{"undoSteps",int(e.history.size())+e.history_offset},
            {"redoSteps",-e.history_offset},{"proxyPhase",e.meshProxy.inspect().phase},
            {"assetImportEnabled",std::getenv("SPLATSHOP_MCP_ASSET_ROOT")!=nullptr},
            {"outputEnabled",std::getenv("SPLATSHOP_MCP_OUTPUT_ROOT")!=nullptr}};
}

std::shared_ptr<SceneNode> layerById(SplatEditor& e,const Json& args) {
    for (auto& node:e.scene.world->children)
        if (!node->hidden && args.at("id")==node->ID) return node;
    throw std::invalid_argument("Unknown layer id. Call editor_state.");
}

Json cameraState(SplatEditor& e) {
    auto& c=*Runtime::controls;
    auto studio=e.cameraStudio->inspect();
    return {{"target",vec(c.target)},{"fovY",GLRenderer::camera->fovy},{"radius",c.radius},{"yaw",c.yaw},{"pitch",c.pitch},
        {"studio",{{"open",studio.open},{"recording",studio.recording},{"playing",studio.playing},
        {"keyframes",studio.keyframes},{"selected",studio.selected},{"frames",studio.frames},
        {"totalFrames",studio.totalFrames},{"recordingState",studio.recordingState},{"seconds",studio.seconds},{"duration",studio.duration}}}};
}

Json capture(int limit) {
    auto fb=GLRenderer::view.framebuffer;
    const int w=fb->width,h=fb->height;
    if (w<=0 || h<=0 || int64_t(w)*h>32000000) throw std::runtime_error("Unsupported viewport dimensions.");
    std::vector<unsigned char> pixels(size_t(w)*h*4);
    glGetTextureImage(fb->colorAttachments[0]->handle,0,GL_RGBA,GL_UNSIGNED_BYTE,GLsizei(pixels.size()),pixels.data());
    const double scale=std::min(1.0,double(limit)/std::max(w,h));
    int width=std::max(1,int(w*scale)),height=std::max(1,int(h*scale));
    std::vector<unsigned char> rgb(size_t(width)*height*3);
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        auto src=pixels.data()+4*(size_t(h-1-y*h/height)*w+x*w/width);
        std::copy_n(src,3,rgb.data()+3*(y*width+x));
    }
    std::string jpg;
    auto write=[](void* ctx,void* data,int n){static_cast<std::string*>(ctx)->append(static_cast<char*>(data),n);};
    if (!stbi_write_jpg_to_func(write,&jpg,width,height,3,rgb.data(),88))
        throw std::runtime_error("Viewport JPEG encoding failed.");
    return {{"width",width},{"height",height},
            {"_image",{{"type","image"},{"mimeType","image/jpeg"},{"data",base64(jpg)}}}};
}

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
    r.resource("splatshop://render/state","Viewport dimensions and renderer.",[e](const Json&){return renderState(*e);});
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
    r.tool("history_step","Undo or redo one editor action. Camera Studio uses a separate history.",
        object({{"action",oneOf({"undo","redo"})}},{"action"}),[e](const Json& p){
            ensureFree(*e);
            if (p.at("action")=="undo") e->undo(); else e->redo();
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
    r.tool("render_set","Choose the Gaussian renderer and update viewport grid, axes and splat size.",
        object({{"renderer",oneOf({"3dgs","perspective","sort_free"})},{"grid",boolean()},
               {"axes",boolean()},{"splatSize",num(0.01,10)}}),[e](const Json& p){
            auto& s=e->settings;
            if (e->cameraStudio->inspect().recording) throw std::runtime_error("Recording in progress.");
            if (p.contains("renderer")) setRenderer(*e,p.at("renderer").get<std::string>());
            s.showGrid=p.value("grid",s.showGrid);
            s.showAxes=p.value("axes",s.showAxes);
            s.splatSize=p.value("splatSize",s.splatSize);
            return renderState(*e);
        });
    r.tool("viewport_capture","Return the last rendered editor viewport including overlays as an in-memory JPEG. Does not capture the desktop.",
        object({{"maxSide",integer(160,1920)}}),[](const Json& p){return capture(p.value("maxSide",1100));},true);
    editTools(r,e);
    projectTools(r,e);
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
} // namespace splat_mcp
