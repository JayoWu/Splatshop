#include "CameraRecordingJob.h"
#include "CameraPathIO.h"
#include "writer/MjpegAviWriter.h"

#include <cctype>
#include <limits>
#include <stdexcept>
#include <utility>

struct CameraRecordingJob::Impl {
	CameraPath path;
	CameraOutputSettings output;
	MjpegAviWriter writer;
	uint32_t frameTotal = 0;
};

CameraRecordingJob::CameraRecordingJob() : impl(std::make_unique<Impl>()) {}
CameraRecordingJob::~CameraRecordingJob() = default;

void CameraRecordingJob::start(const std::filesystem::path& outputFile, CameraPath snapshot, CameraOutputSettings output) {
	if(active()) throw std::runtime_error("A recording is already open.");
	if(snapshot.segmentCount() == 0) throw std::runtime_error("Add at least two cameras before recording.");
	validateCameraPathDocument({snapshot, output});
	auto extension = outputFile.extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	if(extension != ".avi") throw std::runtime_error("Use an .avi output filename.");
	if(!output.overwriteVideo && std::filesystem::exists(outputFile))
		throw std::runtime_error("Output already exists. Change the filename or enable overwrite.");
	// 与原录制相同：至少两帧，开路径包含末端，闭环不重复末端。
	float frames = std::ceil(snapshot.duration() * output.fps);
	if(!std::isfinite(frames) || double(frames) > std::numeric_limits<uint32_t>::max())
		throw std::runtime_error("Camera path is too long to record.");
	impl->writer.open(outputFile, output.width, output.height, output.fps, output.overwriteVideo);
	impl->path = std::move(snapshot);
	impl->output = output;
	impl->frameTotal = std::max(2u, uint32_t(frames));
}

void CameraRecordingJob::append(const std::vector<uint8_t>& rgb) {
	if(!active()) throw std::runtime_error("No recording is open.");
	if(completed()) throw std::runtime_error("All camera path frames have been recorded.");
	impl->writer.append(rgb, impl->output.jpegQuality);
}

bool CameraRecordingJob::stop() { return impl->writer.close(); }
bool CameraRecordingJob::active() const { return impl->writer.isOpen(); }
bool CameraRecordingJob::completed() const { return impl->frameTotal > 0 && frameCount() >= impl->frameTotal; }
uint32_t CameraRecordingJob::frameCount() const { return impl->writer.frameCount(); }
uint32_t CameraRecordingJob::totalFrames() const { return impl->frameTotal; }

float CameraRecordingJob::sampleTime() const {
	if(impl->frameTotal < 2) return 0;
	uint32_t index = std::min(frameCount(), impl->frameTotal - 1);
	return impl->path.duration() * float(index) /
		float(impl->path.closed ? impl->frameTotal : impl->frameTotal - 1);
}

CameraKeyframe CameraRecordingJob::pose() const { return impl->path.sample(sampleTime()); }
int CameraRecordingJob::width() const { return impl->output.width; }
int CameraRecordingJob::height() const { return impl->output.height; }
int CameraRecordingJob::quality() const { return impl->output.jpegQuality; }
