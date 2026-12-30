// Only linked into SplatEditorParity. The isolated test process runs the real
// Assistant on the render thread. No desktop input or test-only MCP tools.
#include "SplatEditor.h"
#include "ai_assistant/Session.h"
#include "editor/EditorRuntime.h"
#include "editor/GaussianScope.h"
#include "actions/SpatialSelectAction.h"
#include <filesystem>
#include <fstream>

namespace {
using assistant::Json;
namespace fs=std::filesystem;

bool allowed(const Json& call) {
    const auto name=call.at("name").get<std::string>();
    if (name=="editor_transaction") {
        for (const auto& child:call.at("arguments").at("commands"))
            if (child.at("name")=="editor_transaction" || !allowed(child)) return false;
        return true;
    }
    return name=="select_box" || name=="selection_all" || name=="selection_clear"
        || name=="select_rectangle" || name=="select_brush" || name=="select_sphere"
        || name=="selection_invert" || name=="selection_delete" || name=="selection_keep"
        || name=="selection_restore" || name=="history_step";
}

struct Harness {
    fs::path dir;
    assistant::Session session;
    int sequence=0;
    Json expected;
    int approvals=0;
    Harness(const wchar_t* path,SplatEditor& e):dir(path),session(e.editorRuntime->api()) {}

    void reply(const Json& result) {
        const auto tmp=dir/"reply.tmp";
        std::ofstream(tmp) << result.dump();
        fs::rename(tmp,dir/(std::to_string(sequence++)+".done"));
    }

    void snapshot(SplatEditor& e,int64_t id) {
        const auto layers=splat_editor::selectionLayers(e,id,true);
        const auto& layer=*layers.at(0);
        auto& data=layer.dmng.data;
        auto flags=gaussian_rows::read(data.flags,data.count);
        std::vector<uint8_t> rows;
        rows.reserve(flags.size());
        // Encode even a stale selection bit on a deleted Gaussian.
        for (auto f:flags)
            rows.push_back(((f&FLAGS_SELECTED)?1:0) | ((f&FLAGS_DELETED)?2:0));
        std::ofstream out(dir/"flags.bin",std::ios::binary);
        out.write(reinterpret_cast<const char*>(rows.data()),rows.size());
        out.close();
        if (!out) throw std::runtime_error("Could not write test snapshot.");
        reply({{"revision",layer.contentRevision},{"epoch",layer.indexEpoch},
               {"undo",int(e.history.size())+e.history_offset},{"redo",-e.history_offset}});
    }

    // Exercise the desktop gesture adapter, without injecting mouse events.
    // The test scene has one layer. The wire route uses one API call, whereas
    // the desktop route streams individual samples into the preview mask.
    void gesture(SplatEditor& e,const Json& call) {
        using Mode=splat_editor::SpatialMode;
        const auto& p=call.at("arguments");
        const auto& name=call.at("name");
        const auto layer=splat_editor::selectionLayers(e,p.at("id").get<int64_t>()).front();
        auto& data=layer->dmng.data;
        const auto flags=gaussian_rows::read(data.flags,data.count);
        const auto undo=e.history.size()+e.history_offset;
        SpatialSelectAction input;
        const auto& t=e.desktopPickTarget;
        auto pixel=[&](float x,float y) { return input.pixel(x*t.width,(1.f-y)*t.height); };
        const bool border=p.value("intersection","center")=="border";
        if (name=="select_rectangle") {
            auto& r=p.at("rect");
            // A reverse drag ending inside the previous rectangle must shrink.
            input.rectangle(e,Mode::Replace,pixel(1,1),pixel(0,0),border);
            input.rectangle(e,Mode::Replace,pixel(r.at(2),r.at(3)),pixel(r.at(0),r.at(1)),border);
        } else if (name=="select_brush" || name=="erase_brush" || name=="restore_brush") {
            const auto mode=name=="erase_brush" ? Mode::Erase : name=="restore_brush" ? Mode::Restore : Mode::Add;
            for (const auto& point:p.at("points"))
                input.brush(e,mode,pixel(point.at(0),point.at(1)),p.at("radiusPx"),border,
                            p.value("minSplatSizePx",0.f),true);
        } else if (name=="select_sphere") {
            const auto& c=p.at("center");
            input.sphere(e,{c.at(0).get<float>(),c.at(1).get<float>(),c.at(2).get<float>()},p.at("radius"),true);
        } else throw std::runtime_error("Unknown native gesture.");
        if (!input.stroke || e.history.size()+e.history_offset!=undo)
            throw std::runtime_error("Gesture preview failed or created history.");
        const auto during=gaussian_rows::read(data.flags,data.count);
        size_t highlighted=0;
        constexpr unsigned preview=FLAGS_HIGHLIGHTED|FLAGS_HIGHLIGHTED_NEGATIVE;
        for (size_t i=0;i<flags.size();++i) {
            if ((flags[i]^during[i])&~preview) throw std::runtime_error("Preview changed persistent flags.");
            if (during[i]&preview) ++highlighted;
        }
        input.finish(e);
        for (auto f:gaussian_rows::read(data.flags,data.count))
            if (f&preview) throw std::runtime_error("Gesture left a stale highlight.");
        reply({{"highlighted",highlighted}});
    }

    void poll(SplatEditor& e) {
        if (session.busy()) {
            session.poll();
            if (session.needsApproval()) {
                const auto& proposed=session.proposal();
                if (++approvals!=1 || proposed.at("name")!=expected.at("name") ||
                    proposed.at("arguments")!=expected.at("arguments")) {
                    session.cancel();
                    throw std::runtime_error("Unexpected Assistant proposal.");
                }
                session.decide(true);
            }
            if (!session.busy()) reply({{"status",session.status},{"approvals",approvals},
                                        {"last",session.transcript.back().text}});
            return;
        }
        std::ifstream file(dir/(std::to_string(sequence)+".cmd"));
        if (!file) return;
        auto request=Json::parse(file);
        if (request.contains("snapshot")) return snapshot(e,request.at("snapshot"));
        if (request.contains("gesture")) return gesture(e,request.at("gesture"));
        if (request.contains("native")) {
            const auto& op=request.at("native");
            if (op=="selection_all") e.selectAll_undoable();
            else if (op=="selection_clear") e.deselectAll_undoable();
            else if (op=="selection_invert") e.invertSelection_undoable();
            else if (op=="selection_delete") e.deleteSelection_undoable();
            else if (op=="selection_restore") e.revertDeletion();
            else if (op=="undo") e.undo();
            else if (op=="redo") e.redo();
            else throw std::runtime_error("Unknown native selection command.");
            return reply({{"native",op}});
        }
        expected=request.at("call");
        if (!allowed(expected)) throw std::runtime_error("Unsupported test command.");
        approvals=0;
        session.transcript.clear();
        session.transcript.push_back({"user",request.at("prompt").get<std::string>()});
        auto port=request.at("port").get<uint16_t>();
        session.start({{"action","chat"},{"toolMode","auto"},{"provider","custom"},
                       {"model","fixture"},{"key","fixture-only"},
                       {"base","http://127.0.0.1:"+std::to_string(port)+"/v1"}});
    }
};
} // namespace

void pollSelectionTest(SplatEditor& editor) {
    static const auto dir=_wgetenv(L"SPLATSHOP_PARITY_DIR");
    if (!dir || !*dir) return;
    static Harness harness(dir,editor);
    try { harness.poll(editor); }
    catch (const std::exception& error) { harness.reply({{"error",error.what()}}); }
}
