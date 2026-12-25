#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "camera_studio/CameraPathIO.h"

namespace splat_editor {
namespace {
Json outputSettings(const SplatEditor& e,const CameraOutputSettings& output) {
    return {{"width",output.width},{"height",output.height},{"fps",output.fps},
            {"jpegQuality",output.jpegQuality},{"path",e.recordingOutputPath}};
}

Json keyframes(const SplatEditor& e) {
    auto document=e.cameraStudio->document();
    auto& path=document.path;
    Json keys=Json::array();
    float time=0;
    for (const auto& key:path.keys) {
        auto& q=key.orientation;
        keys.push_back({{"index",keys.size()},{"seconds",time},{"position",vec(key.position)},
            {"quaternion",{q.x,q.y,q.z,q.w}},{"fovY",key.fovy},{"secondsToNext",key.secondsToNext}});
        time+=key.secondsToNext;
    }
    return {{"keys",std::move(keys)},{"selected",e.cameraStudio->inspect().selected},{"closed",path.closed},
            {"smooth",path.smooth},{"duration",path.duration()},{"output",outputSettings(e,document.output)}};
}

fs::path newFile(const std::string& path,const std::string& extension) {
    auto file=resolveFile({{"path",path}},true);
    if (!iEndsWith(file.extension().string(),extension)) throw std::invalid_argument("Expected a new "+extension+" file.");
    return file;
}
} // namespace

void cameraTools(EditorApi& r,SplatEditor* e) {
    Json text={{"type","string"}};
    auto index=integer(0,511);
    auto fov=num(5,150);
    r.tool("camera_keyframes","List Camera Studio keyframes with zero-based indices, world positions, XYZW quaternions, "
        "vertical FOV in degrees, segment durations and recording settings. Use camera_studio open and add to create keys.",
        object(),[e](const Json&){return keyframes(*e);},true);
    r.tool("camera_keyframe_update","Patch an existing keyframe in open Camera Studio. Set a world position, "
        "XYZW quaternion or world lookAt point, fovY degrees and/or secondsToNext. Indices start at zero.",
        object({{"index",index},{"position",xyz()},{"quaternion",arrayOf(num(-1,1),4,4)},
                {"lookAt",xyz()},{"fovY",fov},{"secondsToNext",num(.05,600)}},{"index"}),[e](const Json& p){
            if (p.size()==1) throw std::invalid_argument("Specify at least one keyframe parameter.");
            if (p.contains("quaternion") && p.contains("lookAt"))
                throw std::invalid_argument("Choose either lookAt or quaternion.");
            auto& studio=*e->cameraStudio;
            int i=p.at("index");
            if (i>=studio.inspect().keyframes) throw std::invalid_argument("Unknown keyframe index.");
            auto key=studio.document().path.keys.at(i);
            if (p.contains("position")) key.position=readVec(p.at("position"));
            if (p.contains("quaternion")) {
                auto& q=p.at("quaternion");
                key.orientation=glm::quat(q.at(3).get<float>(),q.at(0).get<float>(),
                                          q.at(1).get<float>(),q.at(2).get<float>());
            }
            if (p.contains("lookAt")) {
                auto target=readVec(p.at("lookAt"));
                if (glm::length(target-key.position)<1e-5f) throw std::invalid_argument("Target coincides with camera.");
                key.aimAt(target);
            }
            key.fovy=p.value("fovY",key.fovy);
            key.secondsToNext=p.value("secondsToNext",key.secondsToNext);
            studio.updateKeyframe(i,key);
            return keyframes(*e).at("keys").at(i);
        });
    r.tool("camera_keyframe_delete","Remove one zero-based keyframe from open Camera Studio. Uses Studio history.",
        object({{"index",index}},{"index"}),[e](const Json& p){
            e->cameraStudio->eraseKeyframe(p.at("index"));
            return cameraState(*e);
        },false,true);
    r.tool("camera_path_save","Save the Camera Studio path and output settings to a new relative .json in "
        "SPLATSHOP_MCP_OUTPUT_ROOT. Does not save a video filename.",
        object({{"path",text}},{"path"}),[e](const Json& p)->Json{
            auto doc=e->cameraStudio->document();
            saveCameraPath(newFile(p.at("path"),".json"),doc,false);
            return {{"path",p.at("path")},{"keyframes",doc.path.keys.size()},{"duration",doc.path.duration()}};
        });
    r.tool("camera_path_load","Load a Camera Studio .json under the output or asset root. Open Studio first. "
        "Explicit replace=true required to replace existing keyframes.",
        object({{"path",text},{"root",oneOf({"output","assets"})},{"replace",boolean()}},{"path"}),[e](const Json& p){
            auto& studio=*e->cameraStudio;
            if (studio.inspect().keyframes && !p.value("replace",false))
                throw std::invalid_argument("Replacing current camera keys requires replace=true.");
            studio.replaceDocument(loadCameraPath(resolveFile(p,false)));
            return cameraState(*e);
        },false,true);
    r.tool("camera_record_settings","Configure open Camera Studio recording. Set width, height, fps, jpegQuality "
        "and a new relative .avi path under SPLATSHOP_MCP_OUTPUT_ROOT. No overwrite.",
        object({{"width",integer(16,4096)},{"height",integer(16,4096)},{"fps",integer(1,120)},
                {"jpegQuality",integer(1,100)},{"path",text}}),[e](const Json& p){
            if (p.empty()) throw std::invalid_argument("Provide recording settings or a new filename.");
            auto& studio=*e->cameraStudio;
            auto output=studio.document().output;
            output.width=p.value("width",output.width);
            output.height=p.value("height",output.height);
            output.fps=p.value("fps",output.fps);
            output.jpegQuality=p.value("jpegQuality",output.jpegQuality);
            auto path=p.value("path",e->recordingOutputPath);
            if (p.contains("path")) newFile(path,".avi");
            studio.configureOutput(output);
            e->recordingOutputPath=std::move(path);
            return outputSettings(*e,output);
        });
    r.tool("camera_record","Start silent MJPEG AVI recording of the open Camera Studio path (at least two keys), "
        "or stop early to finalize a partial file. Use a new relative .avi path or camera_record_settings. "
        "Poll editor_state.camera.studio for recordingState, frames and totalFrames.",
        object({{"action",oneOf({"start","stop"})},{"path",text}},{"action"}),[e](const Json& p){
            auto& studio=*e->cameraStudio;
            if (p.at("action")=="start") {
                ensureFree(*e);
                auto path=p.value("path",e->recordingOutputPath);
                if (path.empty()) throw std::invalid_argument("Specify an AVI output path.");
                studio.recordVideo(newFile(path,".avi"));
                e->recordingOutputPath=std::move(path);
            } else {
                if (p.contains("path")) throw std::invalid_argument("Only start accepts a path.");
                studio.stopVideo();
            }
            return cameraState(*e).at("studio");
        });
    r.tool("camera_fov","Set main desktop viewport vertical field of view in degrees. "
        "Existing Camera Studio keys use their own fovY. Pause playback before editing.",
        object({{"degrees",fov}},{"degrees"}),[e](const Json& p){
            auto studio=e->cameraStudio->inspect();
            if (e->ovr->isActive() || studio.recording || studio.playing)
                throw std::runtime_error("Use desktop mode and pause Camera Studio first.");
            GLRenderer::camera->fovy=p.at("degrees").get<double>();
            GLRenderer::camera->update();
            return cameraState(*e);
        });
}
} // namespace splat_editor
