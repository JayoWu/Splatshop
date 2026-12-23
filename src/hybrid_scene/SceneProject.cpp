#include "SceneImport.h"
#include "hybrid_scene/GeometryIO.h"
#include "hybrid_scene/MeshStyle.h"
#include "SplatEditor.h"
#include "tsog/TsogSceneNode.h"
#include <fstream>
#include <algorithm>

namespace {
using Node=std::shared_ptr<SceneNode>;

// Every referenced file must remain in this project, including after resolving links.
fs::path inside(const fs::path& root,const fs::path& file) {
    auto path=fs::canonical(file);
    auto rel=path.lexically_relative(root);
    if (rel.empty() || rel=="." || *rel.begin()=="..")
        throw std::invalid_argument("File outside project directory.");
    return path;
}

double number(const json& x,double limit=1e12) {
    auto value=x.get<double>();
    if (!std::isfinite(value) || std::abs(value)>limit)
        throw std::invalid_argument("Project parameter out of range.");
    return value;
}

Node loadEntry(const fs::path& root,const json& item,bool asset,bool replace) {
    auto name=item.at("name").get<std::string>();
    if (name.empty() || name.size()>512 || name=="." || name==".." ||
        name.find_first_of("/\\:*?\"<>|")!=std::string::npos || name.find('\0')!=std::string::npos)
        throw std::invalid_argument("Invalid project layer name.");
    Node node;
    if (item.value("empty",false)) {
        node=std::make_shared<SNSplats>(name);
    } else {
        auto relative=item.at("file").get<std::string>();
        if (fs::u8path(relative).has_root_path() || relative.find(':')!=std::string::npos ||
            relative.find('\0')!=std::string::npos)
            throw std::invalid_argument("Invalid project path.");
        for (const auto& component:fs::u8path(relative))
            if (component==".." || component==".") throw std::invalid_argument("Invalid relative project path.");
        auto file=inside(root,root/fs::u8path(relative));
        if (!fs::is_regular_file(file)) throw std::runtime_error("Missing project layer file.");
        if (!item.value("media",false)) {
            if (!iEndsWith(file.extension().string(),".ply")) throw std::runtime_error("Expected Gaussian PLY.");
            auto splats=GSPlyLoader::load(file,replace);
            if (!splats->numSplats) node=std::make_shared<SNSplats>(name);
            else node=std::make_shared<SNSplats>(name,splats);
        } else {
            auto ext=file.extension().string();
            if (asset || !(iEndsWith(ext,".ply") || iEndsWith(ext,".obj") || iEndsWith(ext,".tsog")))
                throw std::invalid_argument("Unsupported project media type.");
            if (iEndsWith(ext,".ply") && hybrid_scene::classifyPly(file)!=hybrid_scene::PlyKind::PointCloud)
                throw std::invalid_argument("Expected point cloud media.");
            node=readSceneLayers(file).at(0);
            node->name=name;
            if (auto clip=std::dynamic_pointer_cast<TsogSceneNode>(node)) {
                auto& p=clip->playback;
                p.setLoop(item.at("loop"));
                p.setRate(number(item.at("rate"),4));
                p.seek(number(item.at("seconds")));
                p.setPlaying(item.at("playing"));
            }
            if (auto mesh=std::dynamic_pointer_cast<SNTriangles>(node); mesh && item.contains("material")) {
                hybrid_scene::MeshStyle style(*mesh);
                style.patch(*mesh,item.at("material"));
                style.apply(*mesh);
            }
            if (auto points=std::dynamic_pointer_cast<SNPoints>(node))
                points->manager.data.pixelSize=std::clamp(item.value("pixelSize",2),1,16);
        }
    }
    if (item.contains("transform")) {
        const auto& rows=item.at("transform");
        for (int i=0;i<3;++i) for (int j=0;j<4;++j)
            node->transform[j][i]=float(number(rows.at(i).at(j),1e8));
        if (std::abs(glm::determinant(mat3(node->transform)))<1e-12f)
            throw std::invalid_argument("Singular layer transform.");
    }
    node->visible=item.value("visible",true);
    node->selected=item.value("selected",false);
    node->locked=item.value("locked",false);
    node->hidden=asset;
    if (asset) std::static_pointer_cast<SNSplats>(node)->dmng.data.writeDepth=false;
    return node;
}

json legacyEntries(const fs::path& root,const char* directory) {
    auto list=json::array();
    if (!fs::exists(root/directory)) return list;
    for (auto& entry:fs::directory_iterator(inside(root,root/directory))) {
        if (!entry.is_regular_file() || !iEndsWith(entry.path().extension().string(),".ply")) continue;
        auto path=inside(root,entry.path());
        auto name=path.stem().u8string(), relative=path.lexically_relative(root).generic_u8string();
        list.push_back({{"name",std::string(name.begin(),name.end())},
                        {"file",std::string(relative.begin(),relative.end())}});
    }
    return list;
}
} // namespace

void openSceneProject(SplatEditor& editor,const fs::path& file,bool replace) {
    auto path=fs::canonical(file);
    auto root=path.parent_path();
    if (!fs::is_regular_file(path) || fs::file_size(path)>4*1024*1024)
        throw std::invalid_argument("Expected scene.json up to 4 MiB.");
    std::ifstream in(path,std::ios::binary);
    auto data=json::parse(in,[](int depth,json::parse_event_t,json&) {
        if (depth>32) throw std::invalid_argument("Project nesting limit exceeded.");
        return true;
    });
    const auto& camera=data.at("camera");
    auto yaw=number(camera.at("yaw")), pitch=number(camera.at("pitch")), radius=number(camera.at("radius"));
    auto fov=camera.contains("fovY") ? number(camera.at("fovY"),150) : GLRenderer::camera->fovy;
    if (fov<5) throw std::invalid_argument("Invalid project field of view.");
    if (radius<=0) throw std::invalid_argument("Invalid project camera radius.");
    auto target=Runtime::controls->target;
    for (int i=0;i<3;i++) target[i]=number(camera.at("target").at(i));
    bool legacy=!data.contains("splatshopVersion");
    if (!legacy && data.at("splatshopVersion")!=1) throw std::invalid_argument("Unsupported project version.");
    auto layers=legacy?legacyEntries(root,"splats"):data.at("layers");
    auto assets=legacy?legacyEntries(root,"assets"):data.at("assets");
    if (!layers.is_array() || !assets.is_array() || layers.size()+assets.size()>1024 ||
        (legacy && !fs::is_directory(root/"splats")))
        throw std::invalid_argument("Invalid project layer list.");
    std::vector<Node> staged,library;
    for (auto& entry:layers) staged.push_back(loadEntry(root,entry,false,replace));
    for (auto& entry:assets) library.push_back(loadEntry(root,entry,true,replace));
    auto& live=editor.scene.world->children;
    if (replace) {
        editor.setAction(nullptr);
        editor.clearHistory();
        editor.measurements.clear();
        live.swap(staged);
        AssetLibrary::assets.swap(library);
    } else {
        editor.scene.deselectAllNodes();
        live.insert(live.end(),staged.begin(),staged.end());
        AssetLibrary::assets.insert(AssetLibrary::assets.end(),library.begin(),library.end());
    }
    if (legacy && !live.empty()) editor.setSelectedNode(live.front().get());
    editor.scene.updateTransformations();
    for (auto& node:live) if (auto s=std::dynamic_pointer_cast<SNSplats>(node))
        s->dmng.data.transform=s->transform_global;
    auto& c=*Runtime::controls;
    c.yaw=yaw;
    c.pitch=pitch;
    c.radius=radius;
    c.target=target;
    GLRenderer::camera->fovy=fov;
}
