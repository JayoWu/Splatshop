#include "SkillSession.h"
#include <climits>
#include <stdexcept>

namespace assistant {
namespace {
void require(bool condition) {
    if (!condition) throw std::invalid_argument("Invalid selection skill step.");
}
}

void SkillSession::validate(const Json& args) {
    const auto& m=args.at("mode");
    const auto& id=args.at("id");
    require(args.is_object() && args.size()==4 && args.at("skill").is_string() &&
            args.at("skill").get_ref<const std::string&>().size()<=40 &&
            args.at("shareImages").is_boolean() && id.is_number_integer() && id>=0 && id<=INT_MAX &&
            (m=="preview" || m=="select" || m=="isolate"));
}

void SkillSession::begin(const Json& args) {
    validate(args);
    require(!active());
    const auto camera=api.invoke("editor_state").at("camera");
    orbit={{"yaw",camera.at("yaw")},{"pitch",camera.at("pitch")},
           {"target",camera.at("target")},{"radius",camera.at("radius")}};
    mode=args.at("mode").get<std::string>();
    layer=args.at("id").get<int>();
    steps=captures=trials=review=0;
    movedYaw=nullptr;
    keeping=false;
}

bool SkillSession::needsApproval(const std::string& name,const Json& args) {
    require(active() && ++steps<=180);
    api.validate(name,args);
    if (name=="editor_state") return false;
    if (name=="selection_inspect") {
        require(args.at("id")==layer);
        return false;
    }
    if (name=="camera_set") {
        require((args.size()==1 && args.contains("yaw")) || args==orbit);
        return false;
    }
    if (name=="viewport_capture" || name=="depth_capture") {
        require(++captures<=24);
        return false;
    }
    if (name=="editor_transaction") {
        require(!review && ++trials<=3 && args.value("review",false) &&
                args.at("expectedSelection").at("id")==layer);
        const auto& commands=args.at("commands");
        bool keep=false;
        for (const auto& op:commands) {
            const auto& p=op.at("arguments");
            require(!keep && p.at("id")==layer);
            if (op.at("name")=="selection_keep") {
                require(mode=="isolate" && p.contains("expectedLive") &&
                        p.contains("expectedSelected") && p.contains("expectedSignature"));
                keep=true;
            } else require(op.at("name")=="select_box");
        }
        // The user sees the exact candidate counts before any background is hidden.
        return keep;
    }
    if (name=="transaction_finish") {
        require(review>0 && args.at("reviewId")==review);
        if (args.at("action")=="discard") return false;
        require(mode=="select" || (mode=="isolate" && keeping));
        return !keeping;
    }
    throw std::invalid_argument("Operation outside the authorized selection scope.");
}

void SkillSession::observe(const std::string& name,const Json& args,const Json& result) {
    if (name=="camera_set") {
        movedYaw=args==orbit ? Json(nullptr) : args.at("yaw");
    } else if (name=="editor_transaction" && result.at("changed")==true) {
        review=result.at("reviewId").get<int>();
        keeping=args.at("commands").back().at("name")=="selection_keep";
    } else if (name=="transaction_finish") {
        review=0;
        keeping=false;
    }
}

bool SkillSession::close() {
    if (!active()) return true;
    layer=-1;
    bool ok=true;
    // transaction_finish refuses a stale ticket. Never fall back to global Undo.
    if (review) {
        try { api.invoke("transaction_finish",{{"reviewId",review},{"action","discard"}}); }
        catch (...) { ok=false; }
        review=0;
    }
    if (!movedYaw.is_null()) {
        try {
            const auto camera=api.invoke("editor_state").at("camera");
            if (camera.at("yaw")==movedYaw && camera.at("pitch")==orbit.at("pitch") &&
                camera.at("target")==orbit.at("target") && camera.at("radius")==orbit.at("radius"))
                api.invoke("camera_set",orbit);
            else ok=false;
        } catch (...) { ok=false; }
    }
    return ok;
}
}
