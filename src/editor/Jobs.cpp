#include "Jobs.h"
#include <algorithm>
#include <climits>
#include <stdexcept>

namespace splat_editor {
namespace {
constexpr std::size_t historyLimit = 64;

// Milestones, not an estimate of wall-clock time. Encoding and lifting can
// happen in either order depending on the ROI and the cached scene encoding.
double selectorProgress(const std::string& phase) {
    if (phase == "Snapshotting") return 0.1;
    if (phase == "Lifting") return 0.3;
    if (phase == "Encoding") return 0.5;
    if (phase == "Solving") return 0.75;
    return 0;
}
} // namespace

Json Jobs::Job::snapshot() const {
    return {{"id",id},{"name",name},{"request",request},{"status",status},
            {"phase",phase},{"progress",progress},{"message",message},{"result",result}};
}

void Jobs::Job::observe(const Json& native) {
    phase = native.at("phase").get<std::string>();
    message = native.value("message", "");
    if (selector() && (phase == "Inactive" || phase == "Cancelled")) {
        status = "cancelled";
    } else if (!native.contains("request") || native.at("request") != request) {
        // A direct call or GUI action replaced this operation. Never attach
        // the new request's result to the old job or cancel it on its behalf.
        status = "failed";
        phase = "Stale";
        message = "The native request was replaced.";
    } else if ((selector() ? phase == "PreviewReady" : phase == "preview") && native.value("ready",false)) {
        result = native;
        progress = 1;
        status = "succeeded";
    } else if (selector() && selectorProgress(phase) > 0) {
        progress = std::max(progress, selectorProgress(phase));
    } else if (!selector() && (phase == "building" || phase == "preview")) {
        progress = std::max(progress, phase == "building" ? 0.25 : 0.9);
    } else if (!selector() && phase == "cancelling") {
        status = "cancelling";
    } else if (!selector() && (phase == "idle" || phase == "closed") && message.empty()) {
        status = "cancelled";
    } else {
        status = "failed";
        if (message.empty()) message = "Preview stopped in phase " + phase + ".";
    }
}

Json Jobs::start(const EditorApi& api, const Json& params) {
    const auto name = params.at("name").get<std::string>();
    if (name != "selector_preview" && name != "mesh_proxy_build")
        throw std::invalid_argument("Expected selector_preview or mesh_proxy_build.");
    if (!jobs.empty() && jobs.back().active())
        throw std::runtime_error("An editor job is already active. Wait for it or cancel it first.");
    if (nextId > INT_MAX) throw std::runtime_error("Editor job IDs exhausted.");
    if (api.has("selector_state")) {
        const auto phase = api.invoke("selector_state",Json::object()).at("phase").get<std::string>();
        if (selectorProgress(phase) > 0 || (name == "mesh_proxy_build" && phase != "Inactive"))
            throw std::runtime_error("Finish the current GaussianSelector interaction first.");
    }
    // EditorApi validates the underlying operation's schema before invoking it.
    const auto initial = api.invoke(name,params.at("arguments"));
    Job job{static_cast<int>(nextId),name,initial.at("request").get<std::uint64_t>()};
    job.observe(initial);
    jobs.push_back(std::move(job));
    ++nextId;
    if (jobs.size() > historyLimit) jobs.pop_front();
    return jobs.back().snapshot();
}

void Jobs::poll(const EditorApi& api) {
    if (jobs.empty() || !jobs.back().active()) return;
    auto& job = jobs.back();
    try {
        job.observe(api.invoke(job.selector() ? "selector_state" : "mesh_proxy_state",Json::object()));
    } catch (const std::exception& error) {
        // A failing backend must not unwind the render loop.
        job.status = "failed";
        job.message = error.what();
    }
}

Json Jobs::state(int id) const {
    for (const auto& job : jobs)
        if (job.id == id) return job.snapshot();
    throw std::invalid_argument("Unknown or expired editor job.");
}

Json Jobs::list() const {
    Json records = Json::array();
    for (auto it = jobs.rbegin(); it != jobs.rend(); ++it) records.push_back(it->snapshot());
    return {{"jobs",std::move(records)}};
}

Json Jobs::cancel(const EditorApi& api, int id) {
    if (jobs.empty() || jobs.back().id != id) return state(id);
    // Re-check native identity on the render thread immediately before the
    // mutation. Cancellation of completed jobs is a no-op, including previews.
    poll(api);
    auto& job = jobs.back();
    if (job.status != "running") return job.snapshot();
    if (job.selector()) {
        api.invoke("selector_finish",{{"action","cancel"},{"expectedRequest",job.request}});
        job.status = "cancelled";
        job.phase = "Cancelled";
        job.message = "Selector preview cancelled. Late results will be discarded.";
    } else {
        // Discard suppresses publication immediately, but the native future
        // can still be running. Do not admit a new job until it drains.
        job.observe(api.invoke("mesh_proxy_finish",{{"action","discard"}}));
    }
    return job.snapshot();
}
} // namespace splat_editor
