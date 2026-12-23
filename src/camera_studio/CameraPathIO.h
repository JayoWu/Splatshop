#pragma once

#include <filesystem>
#include "CameraPath.h"

struct CameraPathDocument {
	CameraPath path;
	CameraOutputSettings output;
};

// 失败以异常报告，调用方在完整读取成功后再替换会话。
CameraPathDocument loadCameraPath(const std::filesystem::path& filename);
void saveCameraPath(const std::filesystem::path& filename, const CameraPathDocument& document, bool overwrite=true);

// 文件和录制入口共用相同的数据约束。
void validateCameraPathDocument(const CameraPathDocument& document);
