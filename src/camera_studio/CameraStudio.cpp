#include "CameraStudio.h"
#include "CameraStudioHost.h"
#include "CameraSession.h"
#include "CameraPathIO.h"
#include "CameraRecordingJob.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "ImGuizmo.h"

#include <array>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
struct DisabledScope {
	bool disabled;
	explicit DisabledScope(bool value) : disabled(value) {
		ImGui::PushItemFlag(ImGuiItemFlags_Disabled, value);
		if(value) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.45f);
	}
	~DisabledScope() {
		if(disabled) ImGui::PopStyleVar();
		ImGui::PopItemFlag();
	}
};

float distanceSquared(ImVec2 a, ImVec2 b) {
	return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}
}

struct CameraStudio::Impl {
    explicit Impl(std::unique_ptr<CameraStudioHost> service) : host(std::move(service)) {
        if(!host) throw std::invalid_argument("Camera Studio requires a host.");
    }
    std::unique_ptr<CameraStudioHost> host;
    CameraSession session;
    CameraRecordingJob recordingJob;
    std::string recordingState = "idle";
    void requireEditable() const {
        if (!active() || shutDown || recordingJob.active() || editingMain || gizmoGesture || navGesture)
            throw std::runtime_error("Open Camera Studio and finish recording or camera gestures first.");
    }
    void beginRecording(const fs::path& path, CameraOutputSettings output);
    bool shutDown = false;
    bool editorOpen = false, previewOpen = false;
    bool followMain = false, editingMain = false, navGesture = false, gizmoGesture = false;
    bool viewportCaptured = false, previewVisible = false, previewDragging = false;
    float moveSpeed = 1;
    ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
    bool localGizmo = false, showFrustums = true;
    float markerSize = 0.1f;
    int plane = 0, mapMode = 0, mapDragKey = -1, aimMode = 0, generatorCount = 12;
    glm::vec3 mapCenter{0}, aimTarget{0};
    float mapSpan = 10, planeOffset = 0, orbitRadius = 3, orbitHeight = 1, orbitArc = 360;
    bool appendGenerated = false, drawing = false;
    std::vector<glm::vec3> stroke, mapPoints;
    char pathFile[1024] = "camera_path.json";
    char videoFile[1024] = "camera_path.avi";
    std::string status;
    uintptr_t previewTexture = 0;

    bool active() const { return editorOpen || previewOpen || recordingJob.active(); }
    bool validSelection() const { return session.validSelection(); }
    void checkpoint() { session.checkpoint(); }
    void select(int index) { session.select(index); }
    void changed() { session.changed(); }
    void history(bool redo) { session.history(redo); }
    void itemCheckpoint() { if(ImGui::IsItemActivated()) checkpoint(); }
    CameraKeyframe currentCamera() const { return host->camera(); }
    void applyMainCamera(const CameraKeyframe& pose) { host->applyCamera(pose); }
    void saveOverview() { host->captureOverview(); }
    void restoreOverview() { host->restoreOverview(); }
    void consumeMouse() { host->consumeMouse(); }
    bool projectMain(glm::vec3 world, ImVec2& screen) const {
        auto viewport = host->viewport();
        auto clip = viewport.projection * viewport.view * glm::vec4(world, 1);
        if(clip.w < 0.0001f) return false;
        screen = {(clip.x / clip.w * 0.5f + 0.5f) * viewport.size.x,
            (0.5f - clip.y / clip.w * 0.5f) * viewport.size.y};
        return std::isfinite(screen.x) && std::isfinite(screen.y);
    }
    void addCurrent(bool insert) {
        if(!session.add(currentCamera(), insert)) status = "Camera limit: 512.";
    }
    void refreshMap() {
        try {
            mapPoints = host->sampleScenePoints();
            status = "Drawing map refreshed.";
        } catch(const std::exception& error) { status = error.what(); }
    }
    void generate(std::vector<glm::vec3> positions, bool closed);
    void drawMap();
    void drawOverlay();
    void drawEditor();
    void drawPreview();
    void savePath();
    void loadPath();
    void startRecording();
    void stopRecording(bool completed);
    CameraKeyframe previewPose() const {
        if(recordingJob.active()) return recordingJob.pose();
        if(session.timelinePreview || session.playing) return session.path.sample(session.playhead);
        return session.validSelection() ? session.path.keys[session.selected] : currentCamera();
    }
};

CameraStudio::CameraStudio(std::unique_ptr<CameraStudioHost> host)
    : impl(std::make_unique<Impl>(std::move(host))) {}
CameraStudio::~CameraStudio() { shutdown(); }
bool CameraStudio::isOpen() const { return impl->active(); }

CameraStudio::State CameraStudio::inspect() const {
    auto& session=impl->session;
    return {isOpen(),impl->recordingJob.active(),session.playing,int(session.path.keys.size()),
            session.playhead,session.path.duration(),session.selected,
            impl->recordingJob.frameCount(),impl->recordingJob.totalFrames(),impl->recordingState};
}

CameraPathDocument CameraStudio::document() const {
    return {impl->session.path,impl->session.output};
}

void CameraStudio::replaceDocument(CameraPathDocument doc) {
    impl->requireEditable();
    validateCameraPathDocument(doc);
    doc.output.overwriteVideo=impl->session.output.overwriteVideo;
    impl->session.replaceDocument(std::move(doc.path),doc.output);
}

void CameraStudio::updateKeyframe(int index,CameraKeyframe key) {
    impl->requireEditable();
    auto doc=document();
    doc.path.keys.at(index)=key;
    validateCameraPathDocument(doc);
    key.orientation=cameraNormalizeQuaternion(key.orientation);
    auto& s=impl->session;
    s.checkpoint();
    s.path.keys[index]=key;
    s.select(index);
    s.changed();
}

void CameraStudio::eraseKeyframe(int index) {
    impl->requireEditable();
    auto& s=impl->session;
    if (index<0 || index>=int(s.path.keys.size())) throw std::invalid_argument("Unknown keyframe index.");
    s.select(index);
    s.eraseSelected();
}

void CameraStudio::configureOutput(CameraOutputSettings output) {
    impl->requireEditable();
    auto& s=impl->session;
    validateCameraPathDocument({s.path,output});
    output.overwriteVideo=s.output.overwriteVideo;
    s.checkpoint();
    s.output=output;
}

void CameraStudio::recordVideo(const fs::path& newFile) {
    impl->requireEditable();
    auto output=impl->session.output;
    output.overwriteVideo=false;
    impl->beginRecording(newFile,output);
}

void CameraStudio::stopVideo() {
    if (!impl->recordingJob.active()) throw std::runtime_error("No active recording.");
    impl->stopRecording(false);
    if (impl->recordingState=="failed") throw std::runtime_error("Video finalization failed.");
}

void CameraStudio::addCurrentCamera() {
    if (!isOpen() || impl->recordingJob.active()) throw std::runtime_error("Open Camera Studio and finish recording first.");
    if (!impl->session.add(impl->currentCamera(),false)) throw std::runtime_error("Camera limit reached.");
}

void CameraStudio::setPlayback(bool play,float seconds) {
    auto& session=impl->session;
    if (!isOpen() || impl->recordingJob.active() || session.path.keys.size()<2)
        throw std::runtime_error("Open Camera Studio with at least two keyframes and finish recording first.");
    if (!(seconds>=0 && seconds<=session.path.duration())) throw std::invalid_argument("Invalid playhead time.");
    session.playhead=play && seconds==session.path.duration() ? 0 : seconds;
    session.timelinePreview=true;
    session.playing=play;
    impl->previewOpen=true;
}

void CameraStudio::close() {
    auto& s = *impl;
    if(s.shutDown) return;
    if(s.recordingJob.active()) s.stopRecording(false);
    s.editorOpen = s.previewOpen = s.session.playing = s.editingMain = false;
    s.session.timelinePreview = false;
    s.previewVisible = s.navGesture = s.gizmoGesture = s.viewportCaptured = s.previewDragging = false;
    s.restoreOverview();
}

void CameraStudio::shutdown() {
    if(!impl || impl->shutDown) return;
    close();
    impl->host->shutdown();
    impl->previewTexture = 0;
    impl->shutDown = true;
}

void CameraStudio::open() {
    auto& s = *impl;
    if(s.shutDown) return;
    if(!s.host->availability().desktop) { s.status = "Camera Studio is available in desktop mode."; return; }
    s.host->prepareStudio();
    s.editorOpen = s.previewOpen = true;
    if(s.session.path.keys.empty()) {
        s.mapCenter = s.aimTarget = s.host->overviewTarget();
        s.mapSpan = std::max(s.host->overviewRadius() * 2.5f, 0.1f);
        s.orbitRadius = std::max(s.host->overviewRadius(), 0.01f);
        s.orbitHeight = s.currentCamera().position.z - s.aimTarget.z;
        s.planeOffset = s.currentCamera().position.z;
        s.markerSize = s.orbitRadius * 0.03f;
        s.moveSpeed = std::max(s.orbitRadius * 0.3f, 0.01f);
    }
    s.refreshMap();
}

// 时间推进与输入分开；离线录制由帧序号决定时间，不受界面帧率影响。
void CameraStudio::update(float dt) {
    auto& s = *impl;
    if(s.shutDown) return;
    auto mode = s.host->availability();
    if(!s.active() || !mode.desktop || !mode.guiVisible || !mode.compatibleView) {
        if(s.recordingJob.active()) s.stopRecording(false);
        s.session.playing = s.editingMain = false;
        s.restoreOverview();
        return;
    }
    if(s.recordingJob.active()) s.session.playhead = s.recordingJob.sampleTime();
    else s.session.update(dt);
    if(s.followMain && (s.session.timelinePreview || s.session.playing || s.recordingJob.active())) {
        s.saveOverview(); s.applyMainCamera(s.previewPose()); s.consumeMouse();
    }
}

void CameraStudio::Impl::generate(std::vector<glm::vec3> positions, bool closed) {
	if(positions.size() < 2) { status = "Draw a longer stroke to generate a path."; return; }
	if(positions.size() + (appendGenerated ? session.path.keys.size() : 0) > 512) {
		status = "Camera limit: 512."; return;
	}
	checkpoint();
	if(!appendGenerated) session.path.keys.clear();
	auto base = currentCamera();
	for(size_t i = 0; i < positions.size(); ++i) {
		auto key = base; key.position = positions[i];
		if(aimMode == 0) key.aimAt(aimTarget);
		if(aimMode == 1) {
			auto next = i + 1 < positions.size() ? positions[i + 1] :
				(closed ? positions.front() : positions[i] + positions[i] - positions[i - 1]);
			key.aimAt(next);
		}
		session.path.keys.push_back(key);
	}
	session.path.closed = closed && !appendGenerated;
	select(0); changed(); status = "Path generated. Select a camera to adjust its pose.";
}

bool CameraStudio::handleDesktopInput() {
	auto& s = *impl;
    if(s.shutDown) return false;
    auto mode = s.host->availability();
    if(!s.active() || !mode.guiVisible || !mode.compatibleView || !mode.desktop) return false;
    auto input = s.host->input();
    if(ImGui::GetIO().WantCaptureKeyboard) s.host->disableShortcuts();
	if(s.followMain && (s.session.timelinePreview || s.session.playing || s.recordingJob.active())) {
		s.consumeMouse(); return true;
	}
	if(s.editingMain && s.validSelection() && !s.recordingJob.active()) {
		auto& key = s.session.path.keys[s.session.selected]; auto& io = ImGui::GetIO();
		auto delta = glm::vec2(io.MouseDelta.x, -io.MouseDelta.y);
		bool mouse = !io.WantCaptureMouse;
		bool keyboard = !io.WantCaptureKeyboard && !io.WantTextInput;
		bool rotate = mouse && io.MouseDown[0] && glm::length(delta) > 0;
		bool pan = mouse && io.MouseDown[1] && glm::length(delta) > 0;
		float wheel = mouse ? io.MouseWheel : 0;
		glm::vec3 movement(0);
		if(keyboard) movement = input.movement;
		bool navigation = rotate || pan || wheel != 0 || glm::length(movement) > 0;
		if(navigation && !s.navGesture) s.checkpoint();
		s.navGesture = navigation;
		if(rotate) {
			auto yaw = cameraAngleAxis(-delta.x * 0.003f, glm::vec3(0, 0, 1));
			auto pitch = cameraAngleAxis(delta.y * 0.003f, glm::vec3(1, 0, 0));
			key.orientation = cameraNormalizeQuaternion(yaw * key.orientation * pitch);
		}
		auto rotation = glm::mat3_cast(key.orientation);
		if(pan) key.position += rotation * glm::vec3(-delta.x, -delta.y, 0) * (s.moveSpeed * 0.002f);
		float boost = io.KeyShift ? 4.0f : (io.KeyCtrl ? 0.25f : 1.0f);
		key.position += rotation * movement * s.moveSpeed * boost * float(std::min(input.dt, 0.1));
		key.position -= rotation[2] * wheel * s.moveSpeed * 0.15f;
		s.applyMainCamera(key); s.consumeMouse(); return true;
	}
	s.restoreOverview();
	if(s.recordingJob.active()) { s.consumeMouse(); return true; }
	// gizmo 拖动也会捕获鼠标，不能因此跳过下一帧的 Manipulate。
	if(ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !s.gizmoGesture) {
		s.consumeMouse(); return true;
	}
	if(mode.hasActiveAction) return false;
	if(s.validSelection() && !s.session.playing && !ImGui::GetIO().WantCaptureKeyboard) {
		if(input.keyT) { s.operation = ImGuizmo::TRANSLATE; return true; }
		if(input.keyR) { s.operation = ImGuizmo::ROTATE; return true; }
		// 场景中的删除键只删除当前相机，不影响模型。
		if(input.keyDelete) {
			s.session.eraseSelected(); return true;
		}
	}
	if(s.validSelection() && !s.session.playing) {
		glm::mat4 world = s.session.path.keys[s.session.selected].world();
		auto viewport = s.host->viewport();
		glm::mat4 view = viewport.view, projection = viewport.projection;
		ImGuizmo::SetID(9351); ImGuizmo::SetOrthographic(false);
		ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList());
		ImGuizmo::SetRect(0, 0, viewport.size.x, viewport.size.y);
		bool modified = ImGuizmo::Manipulate(&view[0][0], &projection[0][0], s.operation,
			s.localGizmo ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &world[0][0]);
		bool usingGizmo = ImGuizmo::IsUsing();
		if(usingGizmo && !s.gizmoGesture) s.checkpoint();
		s.gizmoGesture = usingGizmo;
		if(modified) {
			s.session.path.keys[s.session.selected].position = glm::vec3(world[3]);
			s.session.path.keys[s.session.selected].orientation = cameraNormalizeQuaternion(glm::quat_cast(glm::mat3(world)));
			s.changed();
		}
		if(usingGizmo || (ImGuizmo::IsOver() && ImGui::IsMouseDown(0))) {
			s.consumeMouse(); return true;
		}
	}
	if(ImGui::GetIO().WantCaptureMouse) { s.consumeMouse(); return true; }
	if(s.viewportCaptured) {
		if(!ImGui::IsMouseDown(0)) s.viewportCaptured = false;
		s.consumeMouse(); return true;
	}
	if(!ImGui::GetIO().WantCaptureMouse && ImGui::IsMouseClicked(0) && s.showFrustums) {
		int closest = -1; float distance = 16 * 16;
		for(int i = 0; i < int(s.session.path.keys.size()); ++i) {
			ImVec2 screen;
			if(s.projectMain(s.session.path.keys[i].position, screen)) {
				float d = distanceSquared(screen, ImGui::GetMousePos());
				if(d < distance) { distance = d; closest = i; }
			}
		}
		if(closest >= 0) {
			s.select(closest); s.previewOpen = true; s.viewportCaptured = true;
			s.consumeMouse(); return true;
		}
	}
	return false;
}

void CameraStudio::render() {
    auto& s = *impl;
    if(s.shutDown) return;
    auto mode = s.host->availability();
    if(!s.active() || !mode.desktop || !mode.guiVisible || !mode.compatibleView) {
        if(s.recordingJob.active()) s.stopRecording(false);
        return;
    }
    bool recording = s.recordingJob.active();
    if(!recording && (!s.previewOpen || !s.previewVisible)) return;
    int width = recording ? s.recordingJob.width() : std::min(s.session.output.width, 960);
    int height = recording ? s.recordingJob.height() : std::max(16, int(float(width) * s.session.output.height / s.session.output.width));
    try {
        auto frame = s.host->renderPreview({s.previewPose(), width, height, recording});
        s.previewTexture = frame.texture;
        if(recording) {
            s.recordingJob.append(frame.rgb);
            if(s.recordingJob.completed()) s.stopRecording(true);
        }
    } catch(const std::exception& error) {
        std::string message = error.what();
        if(s.recordingJob.active()) {
            s.stopRecording(false);
            s.recordingState="failed";
        }
        s.previewTexture = 0;
        s.status = message;
    }
}

void CameraStudio::Impl::drawMap() {
	int axisX = plane == 2 ? 1 : 0, axisY = plane == 0 ? 1 : 2;
	int axisDepth = plane == 0 ? 2 : (plane == 1 ? 1 : 0);
	ImVec2 origin = ImGui::GetCursorScreenPos();
	ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 80.0f), 235);
	ImGui::InvisibleButton("Path drawing canvas", size);
	bool hovered = ImGui::IsItemHovered(); auto& io = ImGui::GetIO();
	float scale = size.x / mapSpan;
	auto screen = [&](glm::vec3 point) {
		return ImVec2(origin.x + size.x * 0.5f + (point[axisX] - mapCenter[axisX]) * scale,
			origin.y + size.y * 0.5f - (point[axisY] - mapCenter[axisY]) * scale);
	};
	auto world = [&](ImVec2 point) {
		auto value = mapCenter;
		value[axisX] += (point.x - origin.x - size.x * 0.5f) / scale;
		value[axisY] -= (point.y - origin.y - size.y * 0.5f) / scale;
		value[axisDepth] = planeOffset; return value;
	};
	auto draw = ImGui::GetWindowDrawList();
	draw->AddRectFilled(origin, {origin.x + size.x, origin.y + size.y}, IM_COL32(17, 22, 30, 255));
	draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
	float gridStep = std::pow(10.0f, std::floor(std::log10(mapSpan / 8)));
	for(int axis : {axisX, axisY}) {
		float range = mapSpan * (axis == axisX ? 0.5f : size.y / size.x * 0.5f);
		float first = std::floor((mapCenter[axis] - range) / gridStep) * gridStep;
		for(float value = first; value < mapCenter[axis] + range && value < first + gridStep * 200; value += gridStep) {
			auto a = mapCenter, b = mapCenter;
			a[axis] = b[axis] = value;
			int other = axis == axisX ? axisY : axisX;
			a[other] -= mapSpan; b[other] += mapSpan;
			draw->AddLine(screen(a), screen(b), IM_COL32(55, 65, 80, 150));
		}
	}
	for(auto point : mapPoints) draw->AddCircleFilled(screen(point), 1, IM_COL32(120, 139, 155, 65));
	ImVec2 target = screen(aimTarget);
	draw->AddLine({target.x - 6, target.y}, {target.x + 6, target.y}, IM_COL32(115, 200, 255, 255));
	draw->AddLine({target.x, target.y - 6}, {target.x, target.y + 6}, IM_COL32(115, 200, 255, 255));
	if(session.path.segmentCount() > 0) {
		int steps = std::min(1024, session.path.segmentCount() * 32);
		for(int i = 1; i <= steps; ++i)
			draw->AddLine(screen(session.path.sample(session.path.duration() * (i - 1) / steps).position),
				screen(session.path.sample(session.path.duration() * i / steps).position), IM_COL32(150, 187, 255, 255), 2);
	}
	int hoveredKey = -1; float bestDistance = 12 * 12;
	for(int i = 0; i < int(session.path.keys.size()); ++i) {
		auto keyPosition = screen(session.path.keys[i].position);
		float distance = distanceSquared(keyPosition, io.MousePos);
		if(distance < bestDistance) { bestDistance = distance; hoveredKey = i; }
		ImU32 color = i == session.selected ? IM_COL32(255, 200, 70, 255) : IM_COL32(155, 190, 255, 255);
		draw->AddCircleFilled(keyPosition, i == session.selected ? 6 : 4, color);
		auto forward = session.path.keys[i].orientation * glm::vec3(0, 0, -1);
		auto direction = screen(session.path.keys[i].position + forward * mapSpan * 0.05f);
		draw->AddLine(keyPosition, direction, color, 1.5f);
		std::string label = std::to_string(i + 1);
		draw->AddText({keyPosition.x + 7, keyPosition.y - 7}, color, label.c_str());
	}
	for(size_t i = 1; i < stroke.size(); ++i)
		draw->AddLine(screen(stroke[i - 1]), screen(stroke[i]), IM_COL32(255, 190, 70, 255), 2);
	if(session.timelinePreview || recordingJob.active())
		draw->AddCircle(screen(session.path.sample(session.playhead).position), 9, IM_COL32(100, 245, 170, 255), 16, 2);
	draw->PopClipRect();
	if(recordingJob.active() || editingMain) return;
	if(hovered && ImGui::IsMouseClicked(0)) {
		if(hoveredKey >= 0) {
			select(hoveredKey); checkpoint(); mapDragKey = hoveredKey; previewOpen = true;
		} else if(mapMode == 1 && session.path.keys.size() < 512) {
			checkpoint(); auto key = currentCamera(); key.position = world(io.MousePos);
			if(aimMode == 0) key.aimAt(aimTarget);
			session.path.keys.push_back(key); select(int(session.path.keys.size()) - 1); changed();
		} else if(mapMode == 2) {
			drawing = true; stroke = {world(io.MousePos)};
		}
	}
	if(mapDragKey >= 0 && mapDragKey < int(session.path.keys.size()) && ImGui::IsMouseDragging(0)) {
		auto point = world(io.MousePos);
		// 在二维平面上拖动时，保留相机原有的第三轴坐标和朝向。
		point[axisDepth] = session.path.keys[mapDragKey].position[axisDepth];
		session.path.keys[mapDragKey].position = point; changed();
	}
	if(drawing && ImGui::IsMouseDown(0) && hovered && stroke.size() < 4096) {
		auto point = world(io.MousePos);
		if(glm::length(point - stroke.back()) > mapSpan * 0.005f) stroke.push_back(point);
	}
	if(ImGui::IsMouseReleased(0)) {
		mapDragKey = -1;
		if(drawing) {
			drawing = false;
			std::vector<float> lengths(stroke.size(), 0);
			for(size_t i = 1; i < stroke.size(); ++i) lengths[i] = lengths[i - 1] + glm::length(stroke[i] - stroke[i - 1]);
			if(stroke.size() > 1 && lengths.back() > 1e-5f) {
				std::vector<glm::vec3> positions;
				for(int i = 0; i < generatorCount; ++i) {
					float distance = lengths.back() * i / (generatorCount - 1);
					size_t end = std::clamp<size_t>(size_t(std::lower_bound(lengths.begin(), lengths.end(), distance) - lengths.begin()), 1, stroke.size() - 1);
					float u = (distance - lengths[end - 1]) / std::max(lengths[end] - lengths[end - 1], 1e-6f);
					positions.push_back(glm::mix(stroke[end - 1], stroke[end], u));
				}
				generate(std::move(positions), false);
			} else status = "Draw a longer stroke to generate a path.";
			stroke.clear();
		}
	}
	if(hovered && ImGui::IsMouseDragging(2)) {
		mapCenter[axisX] -= io.MouseDelta.x / scale;
		mapCenter[axisY] += io.MouseDelta.y / scale;
	}
	if(hovered && io.MouseWheel != 0)
		mapSpan = std::clamp(mapSpan * std::pow(0.85f, io.MouseWheel), 0.001f, 1e7f);
}

void CameraStudio::Impl::drawOverlay() {
	if(!showFrustums || editingMain || (followMain && session.timelinePreview)) return;
	auto draw = ImGui::GetBackgroundDrawList();
	auto line = [&](glm::vec3 a, glm::vec3 b, ImU32 color, float thickness) {
		ImVec2 sa, sb;
		if(projectMain(a, sa) && projectMain(b, sb)) draw->AddLine(sa, sb, color, thickness);
	};
	if(session.path.segmentCount() > 0) {
		int steps = std::min(2048, session.path.segmentCount() * 24);
		for(int i = 1; i <= steps; ++i)
			line(session.path.sample(session.path.duration() * (i - 1) / steps).position,
				session.path.sample(session.path.duration() * i / steps).position, IM_COL32(140, 175, 255, 220), 2);
	}
	float aspect = float(session.output.width) / session.output.height;
	for(int i = 0; i < int(session.path.keys.size()); ++i) {
		auto& key = session.path.keys[i]; float depth = markerSize;
		float h = depth * std::tan(glm::radians(key.fovy) * 0.5f), w = h * aspect;
		std::array<glm::vec3, 4> corners = {glm::vec3(-w, -h, -depth), {w, -h, -depth}, {w, h, -depth}, {-w, h, -depth}};
		for(auto& point : corners) point = glm::vec3(key.world() * glm::vec4(point, 1));
		ImU32 color = i == session.selected ? IM_COL32(255, 200, 70, 255) : IM_COL32(155, 190, 255, 220);
		for(int j = 0; j < 4; ++j) {
			line(key.position, corners[j], color, 1); line(corners[j], corners[(j + 1) % 4], color, 1.5f);
		}
		ImVec2 screen;
		if(projectMain(key.position, screen)) {
			draw->AddCircleFilled(screen, i == session.selected ? 6 : 4, color);
			std::string label = std::to_string(i + 1);
			draw->AddText({screen.x + 8, screen.y - 8}, color, label.c_str());
		}
	}
	if(session.timelinePreview || recordingJob.active()) {
		ImVec2 position;
		if(projectMain(session.path.sample(session.playhead).position, position))
			draw->AddCircle(position, 10, IM_COL32(100, 245, 170, 255), 16, 2);
	}
}

void CameraStudio::Impl::savePath() {
    try {
        saveCameraPath(fs::u8path(pathFile), {session.path, session.output});
        status = "Camera path saved.";
    } catch(const std::exception& error) { status = error.what(); }
}

void CameraStudio::Impl::loadPath() {
    try {
        auto loaded = loadCameraPath(fs::u8path(pathFile));
        loaded.output.overwriteVideo = session.output.overwriteVideo;
        session.replaceDocument(std::move(loaded.path), loaded.output);
        status = "Camera path loaded.";
    } catch(const std::exception& error) { status = error.what(); }
}

void CameraStudio::Impl::beginRecording(const fs::path& path,CameraOutputSettings output) {
    auto mode=host->availability();
    if(!mode.desktop || !mode.compatibleView || !mode.guiVisible)
        throw std::runtime_error("Use the single desktop view with the GUI visible for Camera Studio recording.");
    recordingJob.start(path,session.path,output);
    recordingState="recording";
    editingMain=false;
    restoreOverview();
    session.playing=false;
    session.timelinePreview=true;
    session.playhead=0;
    previewOpen=true;
    status="Recording AVI (MJPEG), one rendered frame at a time.";
}

void CameraStudio::Impl::startRecording() {
    try { beginRecording(fs::u8path(videoFile),session.output); }
    catch(const std::exception& error) { status=error.what(); }
}

void CameraStudio::Impl::stopRecording(bool completed) {
    uint32_t frames = recordingJob.frameCount();
    bool success = recordingJob.stop(); session.playing = false;
    recordingState = success ? (completed ? "complete" : "stopped") : "failed";
    status = success ? (completed ? "Video saved: " : "Recording stopped; partial video saved: ") +
        std::to_string(frames) + " frames." : "Video finalization failed; check available disk space.";
}

void CameraStudio::Impl::drawEditor() {
	ImGui::SetNextWindowPos({20, 130}, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize({450, 730}, ImGuiCond_FirstUseEver);
	if(!ImGui::Begin("Camera Trajectory", &editorOpen)) { ImGui::End(); return; }
	ImGui::TextWrapped("Draw a path, select cameras, then refine them in the main scene.");
	if(ImGui::Button("Camera preview")) previewOpen = true;
	ImGui::SameLine(); ImGui::Text("%zu cameras | %.2f seconds", session.path.keys.size(), session.path.duration());
	if(recordingJob.active()) {
		ImGui::ProgressBar(float(recordingJob.frameCount()) / recordingJob.totalFrames(), {-1, 0});
		if(ImGui::Button("Stop recording")) stopRecording(false);
	}
	{
		DisabledScope disabled(recordingJob.active() || editingMain);
		if(ImGui::Button("Add current view")) addCurrent(false);
		ImGui::SameLine(); if(ImGui::Button("Insert after selected")) addCurrent(true);
		{
			DisabledScope unavailable(!session.canUndo());
			if(ImGui::Button("Undo path")) history(false);
		}
		ImGui::SameLine(); {
			DisabledScope unavailable(!session.canRedo());
			if(ImGui::Button("Redo path")) history(true);
		}
		ImGui::SameLine(); if(ImGui::Button("Clear path") && !session.path.keys.empty()) {
			session.clear();
		}
		ImGui::SetNextItemWidth(120);
		if(ImGui::Combo("Plane", &plane, "XY (top)\0XZ (front)\0YZ (side)\0"))
			planeOffset = currentCamera().position[plane == 0 ? 2 : (plane == 1 ? 1 : 0)];
		ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::Combo("Mode", &mapMode, "Select / drag\0Add camera\0Draw stroke\0");
		ImGui::SetNextItemWidth(130); ImGui::DragFloat("Plane coordinate", &planeOffset, 0.01f);
		ImGui::SameLine(); if(ImGui::Button("Refresh map")) refreshMap();
		if(ImGui::Button("Fit path")) {
			if(!session.path.keys.empty()) {
				glm::vec3 low = session.path.keys.front().position, high = low;
				for(auto& key : session.path.keys) { low = glm::min(low, key.position); high = glm::max(high, key.position); }
				mapCenter = (low + high) * 0.5f; mapSpan = std::max(glm::length(high - low) * 1.4f, 0.1f);
			}
		}
		ImGui::SameLine(); if(ImGui::Button("Center on main target")) mapCenter = host->overviewTarget();
		drawMap();
		ImGui::TextDisabled("Click camera to select; drag to move. Middle drag: pan; wheel: zoom.");
		if(ImGui::CollapsingHeader("Generate path", ImGuiTreeNodeFlags_DefaultOpen)) {
			ImGui::SetNextItemWidth(180); ImGui::Combo("Camera aim", &aimMode, "Look at target\0Follow path\0Keep current orientation\0");
			ImGui::DragFloat3("Aim target", &aimTarget.x, 0.01f);
			if(ImGui::Button("Use main orbit target")) aimTarget = host->overviewTarget();
			ImGui::SliderInt("Generated cameras", &generatorCount, 2, 128, "%d", ImGuiSliderFlags_AlwaysClamp);
			ImGui::Checkbox("Append generated cameras", &appendGenerated);
			ImGui::DragFloat("Orbit radius", &orbitRadius, 0.01f, 0.001f, 1e6f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::DragFloat("Orbit height", &orbitHeight, 0.01f);
			ImGui::SliderFloat("Orbit arc", &orbitArc, 10, 360, "%.0f degrees", ImGuiSliderFlags_AlwaysClamp);
			if(ImGui::Button("Generate orbit")) {
				std::vector<glm::vec3> positions;
				bool closed = orbitArc >= 359.9f;
				for(int i = 0; i < generatorCount; ++i) {
					float angle = glm::radians(orbitArc) * i / (closed ? generatorCount : generatorCount - 1);
					positions.push_back(aimTarget + glm::vec3(std::cos(angle) * orbitRadius, std::sin(angle) * orbitRadius, orbitHeight));
				}
				generate(std::move(positions), closed);
			}
			ImGui::SameLine(); if(ImGui::Button("Straighten path") && session.path.keys.size() > 2) {
				session.straighten();
			}
		}
		if(ImGui::BeginChild("Camera list", {0, 115}, true)) {
			for(int i = 0; i < int(session.path.keys.size()); ++i) {
				auto& key = session.path.keys[i];
				std::string label = std::format("Camera {:03} | ({:.2f}, {:.2f}, {:.2f})", i + 1, key.position.x, key.position.y, key.position.z);
				if(ImGui::Selectable(label.c_str(), session.selected == i)) { select(i); previewOpen = true; }
			}
		}
		ImGui::EndChild();
		{
			DisabledScope unavailable(!validSelection());
			if(ImGui::Button("Delete camera")) {
				session.eraseSelected();
			}
			ImGui::SameLine(); if(ImGui::Button("Duplicate") && session.path.keys.size() < 512) {
				session.duplicateSelected();
			}
			ImGui::SameLine(); if(ImGui::Button("Earlier") && session.selected > 0) {
				session.moveSelected(-1);
			}
			ImGui::SameLine(); if(ImGui::Button("Later") && session.selected + 1 < int(session.path.keys.size())) {
				session.moveSelected(1);
			}
		}
		bool closed = session.path.closed, smooth = session.path.smooth;
		if(ImGui::Checkbox("Closed path", &closed)) { checkpoint(); session.path.closed = closed; changed(); }
		ImGui::SameLine(); if(ImGui::Checkbox("Smooth position", &smooth)) { checkpoint(); session.path.smooth = smooth; changed(); }
		if(session.path.segmentCount() > 0) {
			float duration = session.path.duration();
			bool modified = ImGui::DragFloat("Path duration", &duration, 0.1f, 0.1f, 3600, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
			itemCheckpoint();
			if(modified) {
				float factor = duration / std::max(session.path.duration(), 0.01f);
				for(int i = 0; i < session.path.segmentCount(); ++i)
					session.path.keys[i].secondsToNext = std::clamp(session.path.keys[i].secondsToNext * factor, 0.05f, 600.0f);
				changed();
			}
		}
	}
	ImGui::Separator();
	{
		DisabledScope disabled(recordingJob.active() || editingMain || session.path.segmentCount() == 0);
		if(ImGui::Button(session.playing ? "Pause" : "Play path")) {
			if(!session.playing && session.playhead >= session.path.duration()) session.playhead = 0;
			session.playing = !session.playing; session.timelinePreview = true;
		}
		ImGui::SameLine(); if(ImGui::Button("Stop / overview")) {
			session.playing = session.timelinePreview = false; session.playhead = 0; restoreOverview();
		}
		ImGui::SameLine(); ImGui::Checkbox("Repeat", &session.loopPlayback);
		if(ImGui::SliderFloat("Timeline", &session.playhead, 0, std::max(session.path.duration(), 0.01f), "%.2f s")) {
			session.playing = false; session.timelinePreview = true;
		}
		ImGui::SliderFloat("Playback speed", &session.playbackSpeed, 0.1f, 3, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
		ImGui::Checkbox("Follow path in main view", &followMain);
	}
	{
		DisabledScope disabled(recordingJob.active() || editingMain);
		if(ImGui::CollapsingHeader("Save / load path")) {
			ImGui::InputText("Path JSON", pathFile, sizeof(pathFile));
			if(ImGui::Button("Save path")) savePath();
			ImGui::SameLine(); if(ImGui::Button("Load path")) loadPath();
		}
		if(ImGui::CollapsingHeader("Record video", ImGuiTreeNodeFlags_DefaultOpen)) {
			auto output = session.output;
			bool modified = ImGui::InputInt("Width", &output.width); itemCheckpoint();
			if(modified) session.output.width = std::clamp(output.width, 16, 4096);
			modified = ImGui::InputInt("Height", &output.height); itemCheckpoint();
			if(modified) session.output.height = std::clamp(output.height, 16, 4096);
			modified = ImGui::InputInt("FPS", &output.fps); itemCheckpoint();
			if(modified) session.output.fps = std::clamp(output.fps, 1, 120);
			modified = ImGui::SliderInt("JPEG quality", &output.jpegQuality, 1, 100); itemCheckpoint();
			if(modified) session.output.jpegQuality = output.jpegQuality;
			ImGui::InputText("Video AVI", videoFile, sizeof(videoFile));
			if(ImGui::Checkbox("Overwrite existing video", &output.overwriteVideo)) {
				checkpoint(); session.output.overwriteVideo = output.overwriteVideo;
			}
			if(ImGui::Button("Record whole path")) startRecording();
			ImGui::TextDisabled("AVI / MJPEG, no audio. UI, camera markers and grid are excluded.");
		}
		ImGui::Checkbox("Show path and cameras in scene", &showFrustums);
		ImGui::DragFloat("Camera marker size", &markerSize, 0.001f, 0.001f, 1000, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	}
	if(!status.empty()) ImGui::TextWrapped("%s", status.c_str());
	ImGui::End();
}

void CameraStudio::Impl::drawPreview() {
	ImGui::SetNextWindowPos({float(std::max(490, int(host->viewport().size.x) - 530)), 130}, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSize({510, 600}, ImGuiCond_FirstUseEver);
	previewVisible = ImGui::Begin("Camera Preview", &previewOpen);
	if(!previewVisible) { ImGui::End(); return; }
	if(session.timelinePreview || recordingJob.active()) ImGui::Text("Path preview | %.2f / %.2f s", session.playhead, session.path.duration());
	else if(validSelection()) ImGui::Text("Selected camera: %d | %.2f s", session.selected + 1, session.path.keyTime(session.selected));
	else ImGui::TextWrapped("Add a camera from the main view, draw a stroke, or generate an orbit.");
	if(recordingJob.active()) {
		ImGui::ProgressBar(float(recordingJob.frameCount()) / recordingJob.totalFrames(), {-1, 0});
		if(ImGui::Button("Stop recording##preview")) stopRecording(false);
	}
	float aspect = float(session.output.width) / session.output.height;
	float width = ImGui::GetContentRegionAvail().x;
	float height = std::min(width / aspect, 310.0f);
	width = height * aspect;
	if(previewTexture) {
		ImVec2 imageStart = ImGui::GetCursorScreenPos();
		ImGui::Image((ImTextureID)(intptr_t)previewTexture,
			{width, height}, {0, 1}, {1, 0});
		ImVec2 afterImage = ImGui::GetCursorScreenPos();
		if(validSelection() && !session.playing && !recordingJob.active() && !session.timelinePreview) {
			ImGui::SetCursorScreenPos(imageStart); ImGui::InvisibleButton("Aim camera in preview", {width, height});
			if(ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) { checkpoint(); previewDragging = true; }
			if(previewDragging && ImGui::IsMouseDown(0)) {
				auto delta = ImGui::GetIO().MouseDelta;
				auto yaw = cameraAngleAxis(-delta.x * 0.003f, glm::vec3(0, 0, 1));
				auto pitch = cameraAngleAxis(-delta.y * 0.003f, glm::vec3(1, 0, 0));
				auto& key = session.path.keys[session.selected]; key.orientation = cameraNormalizeQuaternion(yaw * key.orientation * pitch);
			}
			if(ImGui::IsMouseReleased(0)) previewDragging = false;
			ImGui::SetCursorScreenPos(afterImage);
		}
	} else ImGui::Dummy({width, height});
	ImGui::TextDisabled("Drag the selected camera preview to adjust its aim.");
	{
		DisabledScope disabled(recordingJob.active() || session.playing || !validSelection());
		if(ImGui::Button(editingMain ? "Back to overview" : "Edit selected in main view")) {
			if(editingMain) { editingMain = false; restoreOverview(); }
			else {
				restoreOverview(); saveOverview(); editingMain = true;
				session.timelinePreview = false; host->cancelAction(); applyMainCamera(session.path.keys[session.selected]); consumeMouse();
			}
		}
		if(editingMain) {
			ImGui::TextWrapped("Main view: left drag to aim; right drag to pan; wheel / WASD to move; Q/E up/down. Shift speeds up.");
			ImGui::DragFloat("Move speed", &moveSpeed, 0.01f, 0.001f, 1e5f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
		} else {
			ImGui::TextWrapped("Overview: click a camera marker, then use its move / rotate gizmo.");
			if(ImGui::RadioButton("Move camera", operation == ImGuizmo::TRANSLATE)) operation = ImGuizmo::TRANSLATE;
			ImGui::SameLine(); if(ImGui::RadioButton("Rotate camera", operation == ImGuizmo::ROTATE)) operation = ImGuizmo::ROTATE;
			ImGui::Checkbox("Local gizmo", &localGizmo);
		}
		if(validSelection()) {
			auto& key = session.path.keys[session.selected];
			auto position = key.position;
			bool modified = ImGui::DragFloat3("Position", &position.x, 0.01f);
			itemCheckpoint();
			if(modified) { key.position = position; changed(); }
			glm::mat4 matrix = key.world(); glm::vec3 translation, rotation, scale;
			ImGuizmo::DecomposeMatrixToComponents(&matrix[0][0], &translation.x, &rotation.x, &scale.x);
			modified = ImGui::DragFloat3("Rotation XYZ", &rotation.x, 0.25f); itemCheckpoint();
			if(modified) {
				glm::vec3 unitScale(1);
				ImGuizmo::RecomposeMatrixFromComponents(&translation.x, &rotation.x, &unitScale.x, &matrix[0][0]);
				key.orientation = cameraNormalizeQuaternion(glm::quat_cast(glm::mat3(matrix))); changed();
			}
			float fovy = key.fovy, seconds = key.secondsToNext;
			modified = ImGui::SliderFloat("Vertical FOV", &fovy, 5, 150, "%.2f degrees"); itemCheckpoint();
			if(modified) { key.fovy = std::clamp(fovy, 5.0f, 150.0f); changed(); }
			modified = ImGui::DragFloat("Seconds to next camera", &seconds, 0.05f, 0.05f, 600, "%.2f s"); itemCheckpoint();
			if(modified) { key.secondsToNext = std::clamp(seconds, 0.05f, 600.0f); changed(); }
			if(ImGui::Button("Use current main view")) {
				checkpoint(); float seconds = key.secondsToNext; key = currentCamera(); key.secondsToNext = seconds; changed();
			}
			ImGui::SameLine(); if(ImGui::Button("Aim at target")) { checkpoint(); key.aimAt(aimTarget); changed(); }
			if(ImGui::Button("Preview from this camera")) { session.playing = false; session.timelinePreview = false; }
		}
	}
	if(!status.empty()) ImGui::TextWrapped("%s", status.c_str());
	ImGui::End();
}

void CameraStudio::drawGui() {
	auto& s = *impl;
	if(s.shutDown) return;
	if(!s.active() || !s.host->availability().desktop) return;
	if(!s.host->availability().compatibleView) {
		if(s.recordingJob.active()) s.stopRecording(false);
		s.status = "Switch off Four Views and Stereo Framebuffer Test to edit camera poses.";
	} else s.drawOverlay();
	if(s.editorOpen) s.drawEditor();
	if(s.previewOpen) s.drawPreview();
	else { s.previewVisible = false; s.editingMain = false; s.restoreOverview(); }
	if(!s.editorOpen && !s.previewOpen) {
		close();
	}
}
