#include "CameraPathIO.h"
#include "json/json.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

bool finitePosition(glm::vec3 value) {
	return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// 原子创建临时目录，避免多次保存相互覆盖；文件始终与目标处于同一文件系统。
struct PendingSave {
	fs::path directory, file;

	explicit PendingSave(const fs::path& destination) {
		static std::atomic<uint64_t> sequence{0};
		auto parent = destination.parent_path();
		if(parent.empty()) parent = ".";
		for(int attempt = 0; attempt < 64; ++attempt) {
			auto token = std::chrono::steady_clock::now().time_since_epoch().count();
			auto candidate = parent / (".camera-path-save-" + std::to_string(token) + "-" + std::to_string(sequence++));
			if(fs::create_directory(candidate)) {
				directory = std::move(candidate);
				file = directory / "path.json";
				return;
			}
		}
		throw std::runtime_error("Cannot create a temporary camera path file.");
	}

	~PendingSave() {
		std::error_code ignored;
		fs::remove(file, ignored);
		fs::remove(directory, ignored);
	}
};

void replaceFile(const fs::path& source, const fs::path& destination) {
#ifdef _WIN32
	// 同卷替换已有目标，不通过删除旧文件来实现覆盖。
	if(!MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		throw std::system_error(int(GetLastError()), std::system_category(), "Cannot replace camera path file");
#else
	fs::rename(source, destination);
#endif
}
}

void validateCameraPathDocument(const CameraPathDocument& document) {
	if(document.path.keys.size() > 512) throw std::runtime_error("Invalid camera count (maximum 512).");
	for(const auto& key : document.path.keys) {
		float norm = cameraQuaternionLength(key.orientation);
		if(!finitePosition(key.position) || !std::isfinite(norm) || norm < 1e-5f ||
			!std::isfinite(key.fovy) || key.fovy < 5 || key.fovy > 150 ||
			!std::isfinite(key.secondsToNext) || key.secondsToNext < 0.05f || key.secondsToNext > 600)
			throw std::runtime_error("Invalid camera pose, FOV or segment duration.");
	}
	const auto& output = document.output;
	if(output.width < 16 || output.height < 16 || output.width > 4096 || output.height > 4096 ||
		output.fps < 1 || output.fps > 120 || output.jpegQuality < 1 || output.jpegQuality > 100)
		throw std::runtime_error("Invalid camera path output settings.");
}

CameraPathDocument loadCameraPath(const fs::path& filename) {
	std::ifstream input(filename);
	if(!input) throw std::runtime_error("Cannot open camera path.");
	if(fs::file_size(filename) > 4 * 1024 * 1024) throw std::runtime_error("Camera path file is too large.");
	Json document=Json::parse(input,[](int depth,Json::parse_event_t,Json&) {
		if (depth>32) throw std::runtime_error("Camera path nesting limit exceeded.");
		return true;
	});
	if(document.value("format", "") != "splatshop-camera-path" || document.value("version", 0) != 1)
		throw std::runtime_error("Unsupported camera path format.");
	CameraPathDocument loaded;
	loaded.path.closed = document.value("closed", false);
	loaded.path.smooth = document.value("smooth", true);
	const auto& cameras = document.at("cameras");
	if(!cameras.is_array() || cameras.size() > 512) throw std::runtime_error("Invalid camera count (maximum 512).");
	for(const auto& item : cameras) {
		auto position = item.at("position").get<std::array<float, 3>>();
		auto quaternion = item.at("quaternion_xyzw").get<std::array<float, 4>>();
		CameraKeyframe key;
		key.position = {position[0], position[1], position[2]};
		key.orientation = {quaternion[3], quaternion[0], quaternion[1], quaternion[2]};
		key.fovy = item.at("fov_y_degrees").get<float>();
		key.secondsToNext = item.at("seconds_to_next").get<float>();
		loaded.path.keys.push_back(key);
	}
	const auto output = document.value("output", Json::object());
	loaded.output.width = output.value("width", 1280);
	loaded.output.height = output.value("height", 720);
	loaded.output.fps = output.value("fps", 30);
	loaded.output.jpegQuality = output.value("jpeg_quality", 90);
	validateCameraPathDocument(loaded);
	for(auto& key : loaded.path.keys) key.orientation = cameraNormalizeQuaternion(key.orientation);
	return loaded;
}

void saveCameraPath(const fs::path& filename, const CameraPathDocument& document, bool overwrite) {
	validateCameraPathDocument(document);
	Json encoded = {{"format", "splatshop-camera-path"}, {"version", 1},
		{"closed", document.path.closed}, {"smooth", document.path.smooth},
		{"output", {{"width", document.output.width}, {"height", document.output.height},
			{"fps", document.output.fps}, {"jpeg_quality", document.output.jpegQuality}}}};
	encoded["cameras"] = Json::array();
	for(const auto& key : document.path.keys) encoded["cameras"].push_back({
		{"position", {key.position.x, key.position.y, key.position.z}},
		{"quaternion_xyzw", {key.orientation.x, key.orientation.y, key.orientation.z, key.orientation.w}},
		{"fov_y_degrees", key.fovy}, {"seconds_to_next", key.secondsToNext}});
	PendingSave temporary(filename);
	{
		std::ofstream output(temporary.file, std::ios::binary);
		if(!output || !(output << encoded.dump(2) << '\n')) throw std::runtime_error("Cannot save camera path.");
		output.flush();
		if(!output) throw std::runtime_error("Cannot finish saving camera path.");
		output.close();
		if(!output) throw std::runtime_error("Cannot close camera path file.");
	}
	// 完整写入后才替换旧文件，失败时原有文件保持不变。
	if (overwrite) replaceFile(temporary.file, filename);
	else if (!fs::copy_file(temporary.file,filename))
		throw std::runtime_error("Cannot create new camera path.");
}
