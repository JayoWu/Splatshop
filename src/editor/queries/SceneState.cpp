#include "SplatEditor.h"
#include "ImageLoader.h"
#include "hybrid_scene/SceneImport.h"
#include "hybrid_scene/MeshStyle.h"
#include "tsog/TsogSceneNode.h"
#include "mesh_proxy/Control.h"
#include "codec/Messages.h"
#include "editor/queries/SceneState.h"


namespace splat_editor {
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
            {"_image",{{"type","image"},{"mimeType","image/jpeg"},{"data",splat_codec::base64(jpg)}}}};
}

} // namespace splat_editor
