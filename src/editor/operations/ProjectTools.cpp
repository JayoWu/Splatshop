#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "hybrid_scene/SceneImport.h"
#include "scene/GaussianBatch.h"
#include "tsog/TsogSceneNode.h"
#include <algorithm>
#include <fstream>

namespace splat_editor {
namespace {
using namespace gaussian_rows;
using Layer=std::shared_ptr<SceneNode>;
using Gaussian=std::shared_ptr<SNSplats>;

fs::path rootPath(bool output) {
#ifdef _WIN32
    auto value=_wgetenv(output ? L"SPLATSHOP_MCP_OUTPUT_ROOT" : L"SPLATSHOP_MCP_ASSET_ROOT");
#else
    auto value=std::getenv(output ? "SPLATSHOP_MCP_OUTPUT_ROOT" : "SPLATSHOP_MCP_ASSET_ROOT");
#endif
    if (!value || !*value || !fs::is_directory(value))
        throw std::invalid_argument(output ? "Set SPLATSHOP_MCP_OUTPUT_ROOT to an existing output directory."
                                           : "Set SPLATSHOP_MCP_ASSET_ROOT to an existing asset directory.");
    return fs::canonical(value);
}

bool within(const fs::path& file,const fs::path& root) {
    auto rel=file.lexically_relative(root);
    return !rel.empty() && *rel.begin()!="..";
}

} // namespace

fs::path experimentFile(const Json& p) {
    auto root=rootPath(true);
    const auto raw=p.at("path").get<std::string>();
    const auto rel=fs::u8path(raw);
    if (rel.has_root_path() || raw.find(':')!=std::string::npos || rel.extension()!=".bin")
        throw std::invalid_argument("Expected a relative .bin candidate path.");
    auto path=fs::canonical(root/rel);
    if (!within(path,root) || !fs::is_regular_file(path) || path.extension()!=".bin")
        throw std::invalid_argument("Candidate must be a regular file in the configured output root.");
    return path;
}

fs::path resolveFile(const Json& p,bool writing,bool allowDirectory) {
    auto raw=p.at("path").get<std::string>();
    auto rel=fs::u8path(raw);
    if (raw.empty() || raw.find(':')!=std::string::npos || rel.has_root_path() || rel.filename().empty())
        throw std::invalid_argument("Expected a relative path under the configured root.");
    for (auto& part:rel) {
        auto component=part.u8string();
        if (component.empty() || component.back()==u8'.' || component.back()==u8' ')
            throw std::invalid_argument("Invalid project path component.");
    }
    auto root=rootPath(writing || p.value("root","output")=="output");
    if (writing) {
        auto parent=fs::canonical(root/rel.parent_path());
        if (!within(parent,root)) throw std::invalid_argument("Output is outside the configured root.");
        auto dest=parent/rel.filename();
        if (fs::exists(fs::symlink_status(dest))) throw std::invalid_argument("Output already exists. Choose a new path.");
        return dest;
    }
    auto file=fs::canonical(root/rel);
    if (allowDirectory && fs::is_directory(file)) file=fs::canonical(file/"scene.json");
    if (!within(file,root) || !fs::is_regular_file(file) || !iEndsWith(file.extension().string(),".json"))
        throw std::invalid_argument("Expected a JSON file inside the configured root.");
    return file;
}

namespace {
void stableScene(SplatEditor& e) {
    requireEditableScene(e);
    auto loaded=[](const Layer& node) {
        if (auto s=std::dynamic_pointer_cast<SNSplats>(node); s && s->splats && s->splats->numSplats)
            throw std::runtime_error("Wait for all Gaussian layers to finish loading.");
    };
    for (auto& n:e.scene.world->children) loaded(n);
    for (auto& n:AssetLibrary::assets) loaded(n);
}

// Stream conventional 3DGS PLY in bounded blocks, padding lower SH degrees with
// zeros on multi-layer export. Project files retain local coordinates and matrix.
uint64_t writePly(const fs::path& path,const std::vector<Gaussian>& layers,bool world,bool selection) {
    int degree=0;
    uint64_t count=0;
    auto accepts=[&](uint32_t f){return !(f&FLAGS_DELETED) && (!selection || (f&FLAGS_SELECTED));};
    for (auto& node:layers) {
        auto& d=node->dmng.data;
        auto flags=read(d.flags,d.count);
        count+=std::count_if(flags.begin(),flags.end(),accepts);
        degree=std::max(degree,d.shDegree);
    }
    if (!count) return 0;
    int perChannel=(degree+1)*(degree+1)-1, stride=17+3*perChannel;
    std::ofstream out(path,std::ios::binary|std::ios::noreplace);
    if (!out) throw std::runtime_error("Cannot create new PLY file.");
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out<<SplatsyFilesWriter::createHeader(count,degree);
    for (auto& node:layers) {
        const auto& d=node->dmng.data;
        mat4 matrix=world?node->transform:mat4(1);
        vec3 scale(1),translation,skew;
        vec4 perspective;
        quat rotation(1,0,0,0);
        if (world) {
            if (!glm::decompose(matrix,scale,rotation,translation,skew,perspective) ||
                glm::any(glm::lessThanEqual(scale,vec3(0))) || glm::length(skew)>1e-4f)
                throw std::invalid_argument("PLY export requires a positive, unsheared layer transform.");
            rotation=glm::conjugate(rotation);
        }
        auto basis=glm::mat3_cast(rotation);
        for (size_t start=0;start<d.count;start+=batchSize) {
            size_t n=std::min(batchSize,size_t(d.count)-start);
            Batch b(d,start,n);
            auto colors=read(d.color+start,n);
            auto flags=read(d.flags+start,n);
            std::vector<float> rows(n*stride,0);
            size_t used=0;
            for (size_t i=0;i<n;i++) {
                if (!accepts(flags[i])) continue;
                float* row=rows.data()+stride*used++;
                vec3 pos=vec3(matrix*vec4(b.position[i],1));
                auto color=colors[i];
                vec3 rgb=vec3(color.r,color.g,color.b)/65536.f;
                for (int j=0;j<3;j++) {
                    row[j]=pos[j];
                    row[6+j]=(rgb[j]-.5f)/.28209479177387814f;
                }
                if (d.shDegree) {
                    vec3 values[15],rotated[15];
                    std::memcpy(values,b.sh.data()+i*d.numSHCoefficients,d.numSHCoefficients*sizeof(float));
                    if (world) rotateSH(d.shDegree,values,rotated,basis);
                    auto coeff=world?rotated:values;
                    for (int k=0;k<d.numSHCoefficients/3;k++)
                        for (int c=0;c<3;c++) row[9+c*perChannel+k]=coeff[k][c];
                }
                float alpha=std::max(1e-8f,Color::normalize(color.a));
                row[stride-8]=std::log(alpha/(1-alpha));
                for (int j=0;j<3;j++) row[stride-7+j]=std::log(std::max(1e-30f,scale[j]*b.scale[i][j]));
                auto q=b.rotation[i];
                quat orientation=rotation*quat(q.x,q.y,q.z,q.w);
                row[stride-4]=orientation.w;
                row[stride-3]=orientation.x;
                row[stride-2]=orientation.y;
                row[stride-1]=orientation.z;
            }
            out.write(reinterpret_cast<const char*>(rows.data()),used*stride*sizeof(float));
        }
    }
    out.close();
    return count;
}

Json saveProject(SplatEditor& e,const Json& p) {
    stableScene(e);
    auto folder=resolveFile(p,true);
    auto layers=Json::array(),assets=Json::array();
    uint64_t count=0;
    // Only package self-contained formats. Never follow paths supplied by a model
    // or use the layer display name to choose an output file.
    for (auto& node:e.scene.world->children) {
        if (node->hidden || std::dynamic_pointer_cast<SNSplats>(node)) continue;
        auto ext=node->sourceFile.extension().string();
        if (!(iEndsWith(ext,".tsog") || iEndsWith(ext,".obj") || iEndsWith(ext,".ply"))
            || !fs::is_regular_file(node->sourceFile) || fs::canonical(node->sourceFile)!=node->sourceFile)
            throw std::runtime_error("Mixed projects require the original self-contained OBJ, point PLY or TSOG file.");
    }
    if (!fs::create_directory(folder)) throw std::runtime_error("Could not create a new project directory.");
    for (auto sub:{"splats","assets","media"})
        if (!fs::create_directory(folder/sub)) throw std::runtime_error("Cannot create project subdirectory.");
    auto entry=[&](const Layer& node,bool asset,size_t index) {
        auto state=layerState(*node);
        auto name=node->name;
        for (auto& c:name) if (std::strchr("/\\:*?\"<>|",c)) c='_';
        if (name.empty() || name=="." || name=="..") name="Layer";
        Json item={{"name",name},{"visible",node->visible},{"locked",node->locked},
                   {"selected",node->selected},{"transform",state.at("transform")}};
        if (auto g=std::dynamic_pointer_cast<SNSplats>(node)) {
            auto file=std::format("{}/{}.ply",asset?"assets":"splats",index);
            auto written=writePly(folder/file,{g},false,false);
            if (written) item["file"]=file;
            else item["empty"]=true;
            if (!asset) count+=written;
        } else {
            if (asset) throw std::runtime_error("Unsupported project asset.");
            auto file=std::format("media/{}{}",index,node->sourceFile.extension().string());
            fs::copy_file(node->sourceFile,folder/file);
            item["file"]=file;
            item["media"]=true;
            if (auto clip=std::dynamic_pointer_cast<TsogSceneNode>(node)) {
                auto& t=clip->playback;
                item["seconds"]=t.seconds(); item["rate"]=t.rate();
                item["playing"]=t.playing(); item["loop"]=t.loop();
            }
            if (state.contains("material")) item["material"]=state.at("material");
            if (state.contains("pixelSize")) item["pixelSize"]=state.at("pixelSize");
        }
        return item;
    };
    for (auto& node:e.scene.world->children)
        if (!node->hidden) layers.push_back(entry(node,false,layers.size()));
    for (auto& node:AssetLibrary::assets) assets.push_back(entry(node,true,assets.size()));
    auto camera=cameraState(e);
    camera.erase("studio");
    Json manifest={{"splatshopVersion",1},{"camera",camera},{"layers",layers},{"assets",assets}};
    auto data=manifest.dump(2);
    if (data.size()>4*1024*1024 || layers.size()+assets.size()>1024)
        throw std::runtime_error("Project exceeds the manifest limit.");
    std::ofstream out(folder/"scene.json",std::ios::binary|std::ios::noreplace);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out<<data;
    out.close();
    return {{"path",p.at("path")},{"layers",layers.size()},{"assets",assets.size()},{"gaussians",count}};
}

Json exportPly(SplatEditor& e,const Json& p) {
    stableScene(e);
    auto file=resolveFile(p,true);
    if (!iEndsWith(file.extension().string(),".ply")) throw std::invalid_argument("Expected a .ply filename.");
    std::vector<Gaussian> layers;
    for (auto& node:e.scene.world->children) {
        if (node->hidden || (p.contains("id") ? node->ID!=p.at("id") : !node->visible)) continue;
        if (auto g=std::dynamic_pointer_cast<SNSplats>(node)) layers.push_back(g);
    }
    auto count=writePly(file,layers,true,p.value("selectedOnly",false));
    if (!count) throw std::runtime_error("No matching live static Gaussians to export.");
    return {{"path",p.at("path")},{"count",count},{"layers",layers.size()}};
}
} // namespace

void projectTools(EditorApi& r,SplatEditor* editor) {
    Json text={{"type","string"}};
    r.tool("scene_save","Save a new project directory under SPLATSHOP_MCP_OUTPUT_ROOT. Includes static Gaussians, "
        "self-contained OBJ, point PLY, TSOG, layers and orbit camera. Existing files are never overwritten.",
        object({{"path",text}},{"path"}),[editor](const Json& p){return saveProject(*editor,p);});
    r.tool("scene_export","Export live static Gaussians to a new relative .ply under SPLATSHOP_MCP_OUTPUT_ROOT. "
        "Defaults to all visible Gaussian layers. Optionally specify one layer id or selectedOnly.",
        object({{"path",text},{"id",integer(0,INT_MAX)},{"selectedOnly",boolean()}},{"path"}),
        [editor](const Json& p){return exportPly(*editor,p);});
    r.tool("scene_open","Open an existing project directory or scene.json under output (default) or assets root. "
        "Requires explicit replace=true for a nonempty scene. Replaces layers and clears history. Check loading afterward.",
        object({{"path",text},{"root",oneOf({"output","assets"})},{"replace",boolean()}},{"path"}),
        [editor](const Json& p) {
            stableScene(*editor);
            if ((!editor->scene.world->children.empty() || !AssetLibrary::assets.empty() || !editor->history.empty())
                && !p.value("replace",false))
                throw std::runtime_error("Save unsaved changes first. Replacing the scene requires replace=true.");
            openSceneProject(*editor,resolveFile(p,false,true),true);
            return sceneState(*editor);
        },false,true);
}
} // namespace splat_editor
