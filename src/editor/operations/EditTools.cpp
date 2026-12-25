#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "editor/GaussianScope.h"
#include "editor/queries/SelectionEvidence.h"
#include "tsog/TsogSceneNode.h"
#include <algorithm>
#include <limits>

namespace splat_editor {
namespace {
using Layer=std::shared_ptr<SceneNode>;
using namespace gaussian_rows;

std::string nameFor(const Json& p, std::string fallback) {
    auto name=p.value("name",fallback);
    // The regular editor's Save dialog may use a layer name as a file name.
    if (name.empty() || name.size()>240 || name.find_first_not_of(" .")==std::string::npos ||
        name.find_first_of("/\\:*?\"<>|")!=std::string::npos ||
        std::any_of(name.begin(),name.end(),[](unsigned char ch){return ch<32;}))
        throw std::invalid_argument("Expected a nonempty layer name without path or control characters (max 240 bytes).");
    return name;
}

Layer editable(SplatEditor& e,const Json& p,bool allowLocked=false) {
    requireEditableScene(e);
    auto node=layerById(e,p);
    if (node->locked && !allowLocked) throw std::runtime_error("Layer is locked.");
    if (auto s=std::dynamic_pointer_cast<SNSplats>(node); s && s->splats)
        throw std::runtime_error("Wait for the layer to finish loading.");
    return node;
}

Json append(SplatEditor& e,const Layer& layer) {
    // Projects can contain multiple selected nodes. Insertion changes all of them.
    std::vector<Layer> previous;
    e.scene.process<SceneNode>([&](Layer node) {
        if (node->selected) previous.push_back(node);
    });
    auto insert=[&e,layer] {
        e.scene.world->children.push_back(layer);
        e.scene.updateTransformations();
        e.setSelectedNode(layer.get());
    };
    insert();
    e.addAction({.undo=[&e,layer,previous] {
        e.scene.world->remove(layer.get());
        e.scene.deselectAllNodes();
        for (const auto& node:previous) node->selected=true;
    },.redo=insert});
    return layerState(*layer);
}

SplatsLayer combine(SplatEditor& e,const std::vector<Scope>& sources,bool selectedOnly,
                    const std::string& name,const mat4& transform) {
    uint64_t count=0;
    int degree=0,channels=0;
    for (auto& s:sources) {
        size_t n=selectedOnly ? s.selected : s.live;
        if (!n) continue;
        count+=n;
        auto& d=s.layer->dmng.data;
        degree=std::max(degree,d.shDegree);
        channels=std::max(channels,d.numSHCoefficients);
    }
    if (!count && selectedOnly) throw std::runtime_error("No selected Gaussians.");
    size_t available=0,total=0;
    checkTransfer(cuMemGetInfo(&available,&total));
    if (count>INT_MAX || count*(60+4*channels)+128ull*1024*1024>available)
        throw std::runtime_error("Insufficient GPU memory for the new layer.");
    auto out=std::make_shared<SNSplats>(name);
    out->transform=transform;
    out->transform_global=e.scene.world->transform_global*transform;
    auto& data=out->dmng.data;
    data.shDegree=degree;
    data.numSHCoefficients=channels;
    FilterRules rules;
    rules.deleted=FILTER_DELETED_NONDELETED;
    if (selectedOnly) rules.selection=FILTER_SELECTION_SELECTED;
    // filter appends to target space, rotating SH and clearing transient selection bits.
    if (count) out->dmng.commit(count);
    for (auto& s:sources)
        if (selectedOnly ? s.selected : s.live) e.filter(s.layer.get(),out.get(),rules);
    if (data.count!=count) throw std::runtime_error("Could not copy the requested Gaussian rows.");
    data.numUploaded=data.count;
    refresh(e,*out);
    return out;
}

Layer duplicate(SplatEditor& e,const Layer& node,const std::string& name) {
    if (auto g=std::dynamic_pointer_cast<SNSplats>(node))
        return combine(e,{Scope(g)},false,name,g->transform);
    Layer copy;
    if (auto pts=std::dynamic_pointer_cast<SNPoints>(node)) {
        auto points=std::make_shared<SNPoints>(name,pts->points);
        points->manager.data.pixelSize=pts->manager.data.pixelSize;
        copy=points;
    } else if (auto m=std::dynamic_pointer_cast<SNTriangles>(node)) {
        auto mesh=std::make_shared<SNTriangles>(name);
        size_t n=3ull*m->data.count;
        mesh->set(read(m->data.position,n),read(m->data.uv,m->data.uv?n:0),read(m->data.colors,m->data.colors?n:0));
        mesh->material.mode=m->material.mode;
        mesh->material.color=m->material.color;
        mesh->material.doubleSided=m->material.doubleSided;
        mesh->material.wireframe=m->material.wireframe;
        mesh->material.wireWidth=m->material.wireWidth;
        auto& texture=m->material.texture;
        if (texture.data) {
            auto bytes=read(texture.data,size_t(texture.width)*texture.height*4);
            mesh->setTexture({texture.width,texture.height},bytes.data());
            mesh->material.mode=m->material.mode;
        }
        copy=mesh;
    } else if (auto clip=std::dynamic_pointer_cast<TsogSceneNode>(node)) {
        if (node->sourceFile.empty()) throw std::runtime_error("TSOG source unavailable.");
        auto cloned=std::make_shared<TsogSceneNode>(name,tsog::decode(node->sourceFile));
        cloned->playback=clip->playback;
        copy=cloned;
    } else throw std::runtime_error("Unsupported layer type.");
    copy->sourceFile=node->sourceFile;
    copy->transform=node->transform;
    return copy;
}

Json merge(SplatEditor& e,const Json& p) {
    auto source=std::dynamic_pointer_cast<SNSplats>(editable(e,p));
    auto target=std::dynamic_pointer_cast<SNSplats>(editable(e,{{"id",p.at("target")}}));
    if (!source || !target || source==target)
        throw std::runtime_error("Choose two distinct unlocked static 3DGS layers.");
    auto replacement=combine(e,{Scope(target),Scope(source)},false,target->name,target->transform);
    auto& layers=e.scene.world->children;
    auto index=size_t(std::find(layers.begin(),layers.end(),source)-layers.begin());
    auto previous=e.getSelectedNode();
    // Keep the target ID and original row order for any older actions on the undo stack.
    auto exchange=[&e,target,replacement] {
        std::swap(target->dmng,replacement->dmng);
        std::swap(target->thumbnail,replacement->thumbnail);
        target->indexEpoch++;
        refresh(e,*target);
    };
    auto apply=[&e,source,target,exchange] {
        exchange();
        e.scene.world->remove(source.get());
        e.setSelectedNode(target.get());
    };
    apply();
    e.addAction({.undo=[&e,source,previous,index,exchange] {
        exchange();
        auto& list=e.scene.world->children;
        list.insert(list.begin()+std::min(index,list.size()),source);
        e.setSelectedNode(previous.get());
    },.redo=apply});
    return layerState(*target);
}

enum class Edit { Clear, Invert, Delete };

Json changeFlags(SplatEditor& e,const Json& p,Edit op) {
    auto changes=std::make_shared<FlagChanges>();
    size_t selected=0,affected=0;
    for (auto& s:scope(e,p)) {
        FlagChange c{s.layer};
        for (size_t i=0;i<s.flags.size();++i) {
            auto f=s.flags[i];
            if (!(f&FLAGS_DELETED) && ((f&FLAGS_SELECTED) || op==Edit::Invert))
                c.rows.push_back(uint32_t(i));
        }
        if (op==Edit::Invert) selected+=s.live-s.selected;
        affected+=c.rows.size();
        if (!c.rows.empty()) changes->push_back(std::move(c));
    }
    if (op==Edit::Delete && !affected) throw std::runtime_error("No selected Gaussians.");
    applyFlags(e,changes,FLAGS_SELECTED | (op==Edit::Delete ? FLAGS_DELETED : 0u));
    return {{"affected",affected},{"selected",selected}};
}

Json keepSelection(SplatEditor& e,const Json& p) {
    const auto layers=scope(e,p);
    const auto& s=layers.front();
    if (!s.selected || s.selected==s.live)
        throw std::runtime_error("Select part of the layer before keeping the selection.");
    if (s.selected!=p.at("expectedSelected").get<size_t>() || s.live!=p.at("expectedLive").get<size_t>())
        throw std::runtime_error("Selection or live count changed. Check selection_state and preview again.");
    if (p.contains("expectedSignature") && p.at("expectedSignature")!=selectionSignature(s))
        throw std::runtime_error("Selection signature changed. Run selection_inspect and preview again.");

    // Delete the complement directly so the foreground stays selected, including after undo.
    auto changes=std::make_shared<FlagChanges>();
    FlagChange change{s.layer};
    change.rows.reserve(s.live-s.selected);
    for (size_t i=0;i<s.flags.size();++i)
        if (!(s.flags[i] & (FLAGS_SELECTED|FLAGS_DELETED))) change.rows.push_back(uint32_t(i));
    changes->push_back(std::move(change));
    applyFlags(e,changes,FLAGS_DELETED);
    return {{"id",s.layer->ID},{"affected",s.live-s.selected},{"selected",s.selected},
            {"live",s.selected},{"deleted",s.flags.size()-s.selected}};
}

// Exact undo even for nonuniform scale. Store only selected rows, never a full GPU clone.
struct TransformBackup {
    SplatsLayer layer;
    std::vector<uint32_t> rows;
    Batch saved;

    void exchange(bool capture) {
        auto& d=layer->dmng.data;
        size_t channels=d.numSHCoefficients;
        if (capture) {
            saved.position.resize(rows.size());
            saved.scale.resize(rows.size());
            saved.rotation.resize(rows.size());
            saved.sh.resize(rows.size()*channels);
        }
        size_t j=0;
        while (j<rows.size()) {
            size_t start=rows[j], n=std::min(batchSize,size_t(d.count)-start);
            Batch batch(d,start,n);
            while (j<rows.size() && rows[j]<start+n) {
                size_t i=rows[j]-start;
                auto transfer=[capture](auto& stored,auto& live) {
                    if (capture) stored=live;
                    else std::swap(stored,live);
                };
                transfer(saved.position[j],batch.position[i]);
                transfer(saved.scale[j],batch.scale[i]);
                transfer(saved.rotation[j],batch.rotation[i]);
                for (size_t k=0;k<channels;k++) transfer(saved.sh[j*channels+k],batch.sh[i*channels+k]);
                j++;
            }
            if (!capture) batch.upload(d,start);
        }
    }
};

Json transformSelection(SplatEditor& e,const Json& p) {
    if (!p.contains("offset") && !p.contains("degrees") && !p.contains("scale"))
        throw std::invalid_argument("Specify offset, degrees or scale.");
    auto changes=std::make_shared<std::vector<TransformBackup>>();
    size_t count=0;
    Box3 bounds;
    for (auto& s:scope(e,p)) if (s.selected) {
        TransformBackup change{s.layer};
        change.rows.reserve(s.selected);
        for (size_t i=0;i<s.flags.size();++i)
            if ((s.flags[i]&(FLAGS_SELECTED|FLAGS_DELETED))==FLAGS_SELECTED) change.rows.push_back(uint32_t(i));
        change.exchange(true);
        for (auto pos:change.saved.position) {
            auto world=vec3(s.layer->transform_global*vec4(pos,1.f));
            bounds.min=glm::min(bounds.min,world);
            bounds.max=glm::max(bounds.max,world);
        }
        count+=s.selected;
        changes->push_back(std::move(change));
    }
    if (!count) throw std::runtime_error("No selected Gaussians.");
    vec3 pivot=p.contains("pivot")?readVec(p.at("pivot")):(bounds.min+bounds.max)*.5f;
    vec3 offset=p.contains("offset")?readVec(p.at("offset")):vec3(0);
    vec3 degrees=p.contains("degrees")?readVec(p.at("degrees")):vec3(0);
    vec3 scale=p.contains("scale")?readVec(p.at("scale")):vec3(1);
    if (offset==vec3(0) && degrees==vec3(0) && scale==vec3(1))
        return {{"affected",0},{"pivot",vec(pivot)},{"offset",vec(offset)}};
    auto rotation=glm::rotate(mat4(1),glm::radians(degrees.z),vec3(0,0,1));
    rotation=glm::rotate(rotation,glm::radians(degrees.y),vec3(0,1,0));
    rotation=glm::rotate(rotation,glm::radians(degrees.x),vec3(1,0,0));
    mat4 world=glm::translate(mat4(1),pivot+offset)*rotation*
               glm::scale(mat4(1),scale)*glm::translate(mat4(1),-pivot);
    for (auto& c:*changes) {
        auto& g=c.layer->transform_global;
        e.applyTransformation(c.layer->dmng.data,glm::inverse(g)*world*g,true);
        refresh(e,*c.layer);
    }
    auto toggle=[&e,changes] {
        for (auto& c:*changes) {
            c.exchange(false);
            refresh(e,*c.layer);
        }
    };
    e.addAction({.undo=toggle,.redo=toggle});
    return {{"affected",count},{"pivot",vec(pivot)},{"offset",vec(offset)}};
}
} // namespace

void editTools(EditorApi& r,SplatEditor* e) {
    selectionEvidenceTools(r,e);
    auto id=integer(0,INT_MAX);
    Json text={{"type","string"}};
    r.tool("layer_create","Create and select an empty editable Gaussian layer.",
        object({{"name",text}}),[e](const Json& p) {
            requireEditableScene(*e);
            return append(*e,std::make_shared<SNSplats>(nameFor(p,"New Splat Layer")));
        });
    r.tool("layer_delete","Remove one unlocked layer from the scene. Undoable. No files deleted.",
        object({{"id",id}},{"id"}),[e](const Json& p) {
            auto layer=editable(*e,p);
            auto& list=e->scene.world->children;
            auto index=size_t(std::find(list.begin(),list.end(),layer)-list.begin());
            auto previous=e->getSelectedNode();
            auto apply=[e,layer] {
                e->scene.world->remove(layer.get());
                if (layer->selected) e->setSelectedNode(nullptr);
            };
            apply();
            e->addAction({.undo=[e,layer,index,previous] {
                auto& layers=e->scene.world->children;
                layers.insert(layers.begin()+std::min(index,layers.size()),layer);
                e->setSelectedNode(previous.get());
            },.redo=apply});
            return sceneState(*e);
        },false,true);
    r.tool("layer_rename","Rename an unlocked layer. Supply a display name without path characters.",
        object({{"id",id},{"name",text}},{"id","name"}),[e](const Json& p) {
            auto node=editable(*e,p);
            auto old=node->name, name=nameFor(p,"");
            if (old==name) return layerState(*node);
            node->name=name;
            e->addAction({.undo=[node,old]{node->name=old;},.redo=[node,name]{node->name=name;}});
            return layerState(*node);
        });
    r.tool("layer_lock","Set a layer's lock. Locked layers are excluded from selection edits.",
        object({{"id",id},{"locked",boolean()}},{"id","locked"}),[e](const Json& p) {
            auto node=editable(*e,p,true);
            bool old=node->locked, locked=p.at("locked");
            if (old!=locked) {
                node->locked=locked;
                e->addAction({.undo=[node,old]{node->locked=old;},.redo=[node,locked]{node->locked=locked;}});
            }
            return layerState(*node);
        });
    r.tool("layer_duplicate","Duplicate one unlocked layer and select the copy. Deleted Gaussians are skipped.",
        object({{"id",id},{"name",text}},{"id"}),[e](const Json& p) {
            auto node=editable(*e,p);
            auto clone=duplicate(*e,node,nameFor(p,"Layer copy"));
            clone->visible=node->visible;
            return append(*e,clone);
        });
    r.tool("layer_merge","Merge static Gaussian layer id into target and remove the source. Retains target ID. Undoable.",
        object({{"id",id},{"target",id}},{"id","target"}),[e](const Json& p){return merge(*e,p);},false,true);

    auto byLayer=object({{"id",id}});
    r.tool("selection_clear","Clear ordinary Gaussian selection. Optional id limits scope, otherwise visible unlocked layers.",
        byLayer,[e](const Json& p){return changeFlags(*e,p,Edit::Clear);});
    r.tool("selection_invert","Invert selection of live Gaussians on visible unlocked layers, optionally scoped to id.",
        byLayer,[e](const Json& p){return changeFlags(*e,p,Edit::Invert);});
    r.tool("selection_delete","Soft-delete selected Gaussians on visible unlocked layers, optionally scoped to id. Undoable.",
        byLayer,[e](const Json& p){return changeFlags(*e,p,Edit::Delete);},false,true);
    r.tool("selection_keep","Keep the selected Gaussians and soft-delete unselected ones on one visible, unlocked layer. "
        "Verify the foreground visually first. Pass selected and live from selection_state or selection_inspect for this id. "
        "Include expectedSignature from selection_inspect to reject same-count selection changes. One undo step.",
        object({{"id",id},{"expectedSelected",integer(1,INT_MAX)},{"expectedLive",integer(2,INT_MAX)},{"expectedSignature",text}},
               {"id","expectedSelected","expectedLive"}),[e](const Json& p){return keepSelection(*e,p);},false,true);
    r.tool("selection_transform","Transform selected Gaussians on visible unlocked layers, optionally scoped to id. "
        "XYZ scale factors, XYZ rotation degrees and translation offset in world space. Pivot defaults to selection bounds center.",
        object({{"id",id},{"offset",xyz()},{"degrees",xyz(-36000,36000)},{"scale",xyz(0.0001,10000)},{"pivot",xyz()}}),
        [e](const Json& p){return transformSelection(*e,p);});
    r.tool("selection_duplicate","Copy selected Gaussians to a new layer. Original selection remains. Optional id limits scope.",
        object({{"id",id},{"name",text}}),[e](const Json& p) {
            auto layers=scope(*e,p);
            auto transform=layers.size()==1 ? layers.front().layer->transform : mat4(1);
            return append(*e,combine(*e,layers,true,nameFor(p,"Selection copy"),transform));
        });
}
} // namespace splat_editor
