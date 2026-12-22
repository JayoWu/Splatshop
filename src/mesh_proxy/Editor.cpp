#include "SplatEditor.h"
#include "Demo.h"

#include <future>
#include <chrono>
#include <stdexcept>

namespace mesh_proxy {
namespace {
using Clock=std::chrono::steady_clock;
double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now()-start).count();
}
void checkProxyCuda(CUresult code) {
    if (code==CUDA_SUCCESS) return;
    const char* text=nullptr;
    cuGetErrorString(code,&text);
    throw std::runtime_error(text?text:"CUDA error in Mesh Proxy");
}
template<class T> std::vector<T> download(const T* buffer,size_t count) {
    std::vector<T> values(count);
    checkProxyCuda(cuMemcpyDtoH(values.data(),reinterpret_cast<CUdeviceptr>(buffer),count*sizeof(T)));
    return values;
}
struct BufferGPU {
    CUdeviceptr ptr=0;
    size_t bytes=0;
    BufferGPU()=default;
    BufferGPU(const BufferGPU&)=delete;
    BufferGPU& operator=(const BufferGPU&)=delete;
    ~BufferGPU() { if (ptr) cuMemFree(ptr); }
    template<class T> void upload(const std::vector<T>& values) {
        size_t size=values.size()*sizeof(T);
        if (!ptr) { checkProxyCuda(cuMemAlloc(&ptr,size)); bytes=size; }
        if (size!=bytes) throw std::logic_error("Proxy size changed");
        checkProxyCuda(cuMemcpyHtoD(ptr,values.data(),bytes));
    }
};
CudaModularProgram& evaluator() {
    static CudaModularProgram program(std::vector<std::string>{"./src/mesh_proxy/evaluate.cu"});
    if (!program.kernels.contains("evaluateProxy")) throw std::runtime_error("Cannot compile Mesh Proxy CUDA kernel");
    return program;
}
struct Prepared {
    std::vector<Splat> rows;
    std::vector<Color> colors;
    std::vector<Binding> links;
    Mesh mesh;
    double extraction=0,binding=0;
};

Prepared capture(const SNSplats& node,bool selectedOnly,const Demo* demo) {
    Prepared result;
    auto& data=node.dmng.data;
    constexpr size_t batch=65536;
    for (size_t start=0;start<data.count;start+=batch) {
        size_t n=std::min(batch,size_t(data.count)-start);
        auto flags=download(data.flags+start,n);
        auto position=download(data.position+start,n);
        auto scale=download(data.scale+start,n);
        auto rotation=download(data.quaternion+start,n);
        auto color=download(data.color+start,n);
        for (size_t i=0;i<n;++i) {
            if (flags[i]&FLAGS_DELETED || (selectedOnly && !(flags[i]&FLAGS_SELECTED))) continue;
            if (demo && !demo->includes(position[i])) continue;
            result.rows.push_back({position[i],scale[i],rotation[i],Color::normalize(color[i].a),unsigned(start+i)});
            result.colors.push_back(color[i]);
        }
    }
    if (result.rows.empty()) throw std::runtime_error("No live Gaussians in this selection");
    return result;
}

// Copy the same row order, including the complete SH buffer. The editor's
// generic clone compacts deleted rows and cannot preserve binding indices.
std::shared_ptr<SNSplats> makePreview(const SNSplats& node, const Prepared& data) {
    auto& src=node.dmng.data;
    size_t free=0,total=0;
    checkProxyCuda(cuMemGetInfo(&free,&total));
    size_t required=size_t(src.count)*(60+4*src.numSHCoefficients)
        + data.rows.size()*(sizeof(Splat)+sizeof(Binding)+sizeof(Color))
        + data.mesh.vertices.size()*3*sizeof(vec3)+data.mesh.faces.size()*sizeof(uvec3);
    if (required+128*1024*1024>free)
        throw std::runtime_error("Not enough free GPU memory. Use a smaller layer.");
    auto view=std::make_shared<SNSplats>(node.name+" / Mesh Proxy");
    auto& dst=view->dmng.data;
    dst.shDegree=src.shDegree;
    dst.numSHCoefficients=src.numSHCoefficients;
    dst.count=dst.numUploaded=src.count;
    dst.writeDepth=src.writeDepth;
    dst.transform=node.transform_global;
    view->transform=node.transform;
    view->transform_global=node.transform_global;
    view->aabb=node.aabb;
    dst.min=src.min;
    dst.max=src.max;
    view->dmng.commit(src.count);
    auto copy=[&](auto* target,const auto* source,size_t channels=1) {
        if (channels) checkProxyCuda(cuMemcpyDtoD(reinterpret_cast<CUdeviceptr>(target),
            reinterpret_cast<CUdeviceptr>(source),src.count*channels*sizeof(*target)));
    };
    copy(dst.position,src.position);
    copy(dst.scale,src.scale);
    copy(dst.quaternion,src.quaternion);
    copy(dst.color,src.color);
    if (src.shDegree>0) copy(dst.color_resolved,src.color_resolved);
    copy(dst.sphericalHarmonics,src.sphericalHarmonics,src.numSHCoefficients);
    auto flags=download(src.flags,src.count);
    for (auto& flag:flags) flag&=~(FLAGS_SELECTED|FLAGS_HIGHLIGHTED|FLAGS_HIGHLIGHTED_NEGATIVE);
    checkProxyCuda(cuMemcpyHtoD(reinterpret_cast<CUdeviceptr>(dst.flags),flags.data(),flags.size()*sizeof(unsigned)));
    return view;
}

struct Session {
    Prepared data;
    std::shared_ptr<SNSplats> view;
    BufferGPU rows, colors, links, rest, vertices, faces, gains, shadowDepth;
    std::vector<vec3> current, external;
    Edit edit;
    Light light;
    bool fixed=true, dirty=true, wire=false, hadShadow=false;
    float lastMs=0;

    Session(Prepared result,const SNSplats& source) : data(std::move(result)) {
        static_assert(sizeof(Splat)==48 && sizeof(Binding)==96 && sizeof(Color)==8);
        evaluator();
        view=makePreview(source,data);
        rows.upload(data.rows);
        colors.upload(data.colors);
        links.upload(data.links);
        rest.upload(data.mesh.vertices);
        faces.upload(data.mesh.faces);
    }
    void evaluate(const SNSplats& source) {
        auto start=Clock::now();
        current=external.empty()?editMesh(data.mesh,edit):external;
        vertices.upload(current);
        ShadowMap shadow;
        if (light.strength>0) gains.upload(illumination(data.mesh,current,light,&shadow));
        auto& out=view->dmng.data;
        auto* baseColor=source.dmng.data.color;
        if (!shadow.depth.empty()) {
            shadowDepth.upload(shadow.depth);
            float strength=light.strength*(1-light.ambient);
            evaluator().launch("castProxyShadow",{&out.count,&out.position,&baseColor,&out.color,
                &shadowDepth.ptr,&shadow.transform,&shadow.offset,&strength},out.count);
            hadShadow=true;
        } else if (hadShadow) {
            checkProxyCuda(cuMemcpyDtoD(reinterpret_cast<CUdeviceptr>(out.color),
                reinterpret_cast<CUdeviceptr>(baseColor),size_t(out.count)*sizeof(Color)));
            hadShadow=false;
        }
        unsigned count=unsigned(data.rows.size());
        int move=edit.active()||!external.empty(), fixedMode=fixed, lighting=light.strength>0;
        evaluator().launch("evaluateProxy",{&count,&rows.ptr,&links.ptr,&rest.ptr,&vertices.ptr,
            &faces.ptr,&gains.ptr,&colors.ptr,&move,&fixedMode,&lighting,
            &out.position,&out.scale,&out.quaternion,&out.color},count);
        checkProxyCuda(cuStreamSynchronize(0));
        lastMs=float(seconds(start)*1000);
        ++view->contentRevision;
        dirty=false;
    }
    void draw(SplatEditor& e) const {
        auto world=[&](unsigned id){return vec3(view->transform_global*vec4(current[id],1));};
        if (wire) for (auto f:data.mesh.faces) {
            if (*e.h_numLines+3>=MAX_LINES) break;
            for (int i=0;i<3;++i) if (f[i]<f[(i+1)%3])
                e.drawLine(world(f[i]),world(f[(i+1)%3]),0xff6ddc3c);
        }
        if (edit.handle>=0) {
            vec3 center=world(edit.handle);
            for (int i=0;i<3;++i) {
                vec3 extent(0);
                extent[i]=0.013f*data.mesh.span;
                e.drawLine(center-extent,center+extent,0xff2288ff);
            }
        }
    }
};
} // namespace

struct Editor::State {
    bool show=false, selectedOnly=false, cancelled=false;
    Settings settings;
    std::weak_ptr<SNSplats> source;
    uint64_t epoch=0, revision=0;
    unsigned count=0;
    std::future<Prepared> job;
    std::unique_ptr<Session> session;
    std::unique_ptr<Demo> run;
    std::string message;
    char path[512]="mesh-proxy.obj";

    void start(SplatEditor& e) {
        auto node=std::dynamic_pointer_cast<SNSplats>(e.getSelectedNode());
        if (!node || !node->visible || node->locked || node->splats || !node->dmng.data.count)
            throw std::runtime_error("Select a loaded, visible, unlocked static 3DGS layer.");
        auto captured=capture(*node,selectedOnly,run.get());
        source=node;
        epoch=node->indexEpoch;
        revision=node->contentRevision;
        count=node->dmng.data.count;
        cancelled=false;
        message=std::format("Extracting and binding {} Gaussians...",captured.rows.size());
        job=std::async(std::launch::async,[result=std::move(captured),config=settings]() mutable {
            auto t=Clock::now();
            result.mesh=extract(result.rows,config);
            result.extraction=seconds(t);
            t=Clock::now();
            result.links=bindControls(result.rows,result.mesh);
            result.binding=seconds(t);
            return std::move(result);
        });
    }
    void discard() {
        cancelled=true;
        if (auto node=source.lock()) node->renderOverride.reset();
        source.reset();
        session.reset();
        run.reset();
    }
    void keep(SplatEditor& e) {
        auto node=source.lock();
        if (!node || session->dirty) return;
        auto result=session->view;
        result->transform=node->transform;
        result->dmng.data.transform=node->transform_global;
        e.updateBoundingBox(result.get());
        e.createOrUpdateThumbnail(result.get());
        auto world=e.scene.world;
        bool wasVisible=node->visible;
        auto apply=[world,node,result,&e]() {
            node->visible=false;
            world->children.push_back(result);
            e.setSelectedNode(result.get());
        };
        apply();
        e.addAction({
            .undo=[world,node,result,wasVisible,&e]() {
                world->remove(result.get());
                node->visible=wasVisible;
                e.setSelectedNode(node.get());
            },
            .redo=apply
        });
        discard();
        message="Created an editable layer. The source is hidden. Ctrl+Z to undo.";
    }
};

Editor::Editor() : state(std::make_unique<State>()) {}
Editor::~Editor()=default;
void Editor::open() { state->show=true; }
void Editor::demo(const std::filesystem::path& recipe) {
    open();
    try {
        state->run=std::make_unique<Demo>(recipe);
        state->settings=state->run->settings;
    } catch (const std::exception& err) {
        state->message=err.what();
        println(stderr,"Mesh Proxy demo: {}",state->message);
    }
}

void Editor::update(SplatEditor& e) {
    auto& s=*state;
    try {
        if (s.run && s.run->stage<0) {
            auto node=std::dynamic_pointer_cast<SNSplats>(e.getSelectedNode());
            if (!node || node->splats) return;
            // Allow the importer's one-time camera framing to finish first.
            if (s.run->stage==-2) { ++s.run->stage; return; }
            s.run->setup(e,*node);
            s.start(e);
            return;
        }
        if (!s.session && !s.job.valid()) return;
        auto target=s.source.lock();
        if (s.job.valid() && s.cancelled) {
            if (s.job.wait_for(std::chrono::seconds(0))==std::future_status::ready) s.job.get();
            return;
        }
        if (!target || target->indexEpoch!=s.epoch || target->contentRevision!=s.revision ||
            target->dmng.data.count!=s.count || !e.scene.find([&](SceneNode* n){return n==target.get();}))
            throw std::runtime_error("Source changed. Build a new proxy.");
        if (s.job.valid()) {
            if (s.job.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
            s.session=std::make_unique<Session>(s.job.get(),*target);
            s.message.clear();
            target->renderOverride=s.session->view;
        }
        auto& session=*s.session;
        if (session.dirty) session.evaluate(*target);
        session.view->transform_global=target->transform_global;
        if (s.show && target->visible) session.draw(e);
    } catch (const std::exception& err) {
        s.message=err.what();
        println(stderr,"Mesh Proxy: {}",s.message);
        s.discard();
    }
}

void Editor::afterRender(SplatEditor& e) {
    auto& s=*state;
    if (!s.run || !s.session || s.session->dirty) return;
    auto& session=*s.session;
    auto& demo=*s.run;
    // The renderer amortizes SH color resolution over ten frames.
    if (++demo.warmup<12) return;
    demo.warmup=0;
    try {
        switch (demo.stage) {
        case 0:
            demo.capture(e,"rest");
            exportObj(demo.directory/"rest.obj",session.data.mesh,session.current);
            session.wire=true;
            break;
        case 1:
            demo.capture(e,"proxy");
            session.wire=false;
            session.edit=demo.edit;
            session.fixed=false;
            session.dirty=true;
            break;
        case 2:
            demo.capture(e,"affine");
            session.fixed=true;
            session.dirty=true;
            break;
        case 3:
            demo.capture(e,"fixed");
            demo.fixedMs=session.lastMs;
            exportObj(demo.directory/"fixed.obj",session.data.mesh,session.current);
            demo.verify(*s.source.lock(),*session.view,session.data.mesh,session.current,
                        session.data.rows,session.data.links);
            session.light=demo.light;
            session.light.cast=false;
            session.dirty=true;
            break;
        case 4:
            demo.capture(e,"self");
            session.light.cast=demo.light.cast;
            session.dirty=true;
            break;
        case 5:
            demo.capture(e,"lit");
            demo.finish(*s.source.lock(),*session.view,session.data.rows,
                        session.data.extraction,session.data.binding,session.lastMs);
            s.message=std::format("Demo saved. Extraction {:.2f}s, binding {:.2f}s.",
                                  session.data.extraction,session.data.binding);
            println("Mesh Proxy: {}",s.message);
            s.run.reset();
            return;
        }
        ++demo.stage;
    } catch (const std::exception& err) {
        s.message=err.what();
        println(stderr,"Mesh Proxy demo: {}",s.message);
        s.run.reset();
    }
}

void Editor::panel(SplatEditor& e) {
    auto& s=*state;
    if (!s.show) return;
    ImGui::SetNextWindowSize(ImVec2(374,605),ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(18,100),ImGuiCond_FirstUseEver);
    bool expanded=ImGui::Begin("Mesh Proxy",&s.show);
    if (expanded) try {
        ImGui::TextDisabled("MESH-DRIVEN 3DGS    /    I3D 2026");
        ImGui::Separator();
        if (!s.message.empty()) ImGui::TextWrapped("%s",s.message.c_str());
        if (s.run) ImGui::Text("Running scene check...");
        else if (s.job.valid()) {
            if (!s.cancelled && ImGui::Button("Discard when ready")) s.discard();
        } else if (!s.session) {
            auto node=std::dynamic_pointer_cast<SNSplats>(e.getSelectedNode());
            if (node) ImGui::TextWrapped("%s  /  %u splats",node->name.c_str(),node->dmng.data.count);
            else ImGui::TextWrapped("Select a static Gaussian layer in Layers.");
            ImGui::TextWrapped("Use a single object or select a region to exclude the background.");
            ImGui::Checkbox("Selected splats only",&s.selectedOnly);
            int level=s.settings.resolution==32?0:s.settings.resolution==64?1:2;
            if (ImGui::Combo("Grid",&level,"32\0" "64\0" "128\0")) s.settings.resolution=32<<level;
            ImGui::SliderFloat("Opacity",&s.settings.threshold,0.02f,0.95f);
            if (ImGui::Button("Build proxy")) s.start(e);
        } else {
            auto& a=*s.session;
            auto& data=a.data;
            ImGui::Text("%zu splats   /   %zu triangles",data.rows.size(),data.mesh.faces.size());
            ImGui::TextDisabled("Build %.2fs   Last update %.2f ms",data.extraction+data.binding,a.lastMs);
            ImGui::Checkbox("Wireframe",&a.wire);
            ImGui::SameLine();
            a.dirty|=ImGui::Checkbox("Fixed exterior distance",&a.fixed);
            if (ImGui::Button("Reset preview")) {
                a.edit={}; a.light={}; a.external.clear(); a.dirty=true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Discard")) { s.discard(); s.message.clear(); }
            else if (!a.dirty) {
                ImGui::SameLine();
                if (ImGui::Button("Keep as new layer")) s.keep(e);
            }
            if (s.session) {
                auto& edit=a.edit;
                if (a.external.empty() && ImGui::CollapsingHeader("Deform",ImGuiTreeNodeFlags_DefaultOpen)) {
                    a.dirty|=ImGui::Combo("Axis",&edit.axis,"X\0Y\0Z\0");
                    a.dirty|=ImGui::Checkbox("Swap bend plane",&edit.alternatePlane);
                    a.dirty|=ImGui::SliderFloat("Bend",&edit.bend,-1.8f,1.8f);
                    a.dirty|=ImGui::SliderFloat("Twist",&edit.twist,-3.14f,3.14f);
                    a.dirty|=ImGui::SliderFloat("Wave",&edit.wave,-0.15f,0.15f);
                    a.dirty|=ImGui::SliderFloat("Stretch",&edit.stretch,-0.65f,1.0f);
                    ImGui::TextWrapped("Hover the surface and press P to pin the nearest proxy vertex.");
                    if (!ImGui::GetIO().WantCaptureKeyboard && ImGui::IsKeyPressed(GLFW_KEY_P,false)) {
                        vec3 hit=vec3(glm::inverse(a.view->transform_global)*vec4(e.deviceState.hovered_pos,1));
                        float dist=0.1f*data.mesh.span;
                        int best=-1;
                        for (size_t i=0;i<a.current.size();++i) {
                            float d=glm::length(hit-a.current[i]);
                            if (d<dist) { dist=d; best=int(i); }
                        }
                        if (best>=0) { edit.handle=best; edit.translation=vec3(0); a.dirty=true; }
                    }
                    if (edit.handle>=0) {
                        ImGui::Text("Vertex %d",edit.handle);
                        a.dirty|=ImGui::SliderFloat3("Offset",&edit.translation.x,-0.3f,0.3f);
                        a.dirty|=ImGui::SliderFloat("Falloff",&edit.radius,0.02f,0.7f);
                    }
                }
                if (ImGui::CollapsingHeader("Directional light",ImGuiTreeNodeFlags_DefaultOpen)) {
                    auto& l=a.light;
                    a.dirty|=ImGui::SliderFloat("Strength",&l.strength,0,1);
                    a.dirty|=ImGui::SliderFloat3("Direction",&l.direction.x,-1,1);
                    if (norm2(l.direction)<1e-8f) l.direction.z=1;
                    a.dirty|=ImGui::ColorEdit3("Light color",&l.color.x);
                    a.dirty|=ImGui::SliderFloat("Ambient",&l.ambient,0,1);
                    a.dirty|=ImGui::Checkbox("Self shadows",&l.shadows);
                    a.dirty|=ImGui::Checkbox("Cast onto unbound splats",&l.cast);
                }
                if (ImGui::CollapsingHeader("External proxy (OBJ)")) {
                    ImGui::InputText("Path",s.path,sizeof(s.path));
                    if (ImGui::Button("Export current OBJ")) {
                        exportObj(fs::u8path(s.path),data.mesh,a.current);
                        s.message="Proxy exported. Preserve vertex and face order.";
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Load edited OBJ")) {
                        a.external=importObj(fs::u8path(s.path),data.mesh);
                        a.edit={}; a.dirty=true;
                        s.message="External deformation active. Reset preview to resume local editing.";
                    }
                }
                ImGui::TextDisabled("Keep the new layer before saving.");
            }
        }
    } catch (const std::exception& err) { s.message=err.what(); }
    ImGui::End();
    if (!s.show) { s.discard(); s.message.clear(); }
}
} // namespace mesh_proxy
