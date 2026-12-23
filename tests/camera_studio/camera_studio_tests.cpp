#include "camera_studio/CameraPath.h"
#include "camera_studio/CameraPathIO.h"
#include "camera_studio/CameraRecordingJob.h"
#include "camera_studio/CameraSession.h"
#include "json/json.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

void check(bool condition, const std::string& message) {
    if(!condition) throw std::runtime_error(message);
}

bool approx(float a, float b, float tolerance = 1e-4f) {
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tolerance;
}

bool approx(glm::vec3 a, glm::vec3 b, float tolerance = 1e-4f) {
    return approx(a.x, b.x, tolerance) && approx(a.y, b.y, tolerance) && approx(a.z, b.z, tolerance);
}

bool sameRotation(glm::quat a, glm::quat b) {
    a = cameraNormalizeQuaternion(a);
    b = cameraNormalizeQuaternion(b);
    return approx(std::abs(a.w*b.w + a.x*b.x + a.y*b.y + a.z*b.z), 1.0f);
}

template<class F> void expectFailure(F&& operation, const std::string& message) {
    bool failed = false;
    try { operation(); } catch(const std::exception&) { failed = true; }
    check(failed, message);
}

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory() {
        const auto token = std::chrono::steady_clock::now().time_since_epoch().count();
        for(int attempt = 0; attempt < 100; ++attempt) {
            auto candidate = fs::temp_directory_path() /
                ("splatshop-camera-tests-" + std::to_string(token) + "-" + std::to_string(attempt));
            if(fs::create_directory(candidate)) { path = std::move(candidate); return; }
        }
        throw std::runtime_error("Cannot create isolated test directory");
    }
    ~TemporaryDirectory() {
        if(!path.empty()) { std::error_code error; fs::remove_all(path, error); }
    }
};

std::vector<uint8_t> readBytes(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    check(bool(input), "Cannot read test output " + file.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void writeJson(const fs::path& file, const Json& document) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output << document.dump(2);
    output.close();
    check(bool(output), "Cannot write JSON fixture");
}

CameraPath straightPath() {
    CameraPath path;
    path.smooth = false;
    CameraKeyframe a, b;
    a.position = {0, 2, 4}; a.secondsToNext = 1; a.fovy = 40;
    b.position = {4, 6, 8}; b.fovy = 80;
    b.orientation = cameraAngleAxis(glm::radians(90.0f), {0, 0, 1});
    path.keys = {a, b};
    return path;
}

CameraOutputSettings smallOutput() {
    CameraOutputSettings output;
    output.width = 16; output.height = 24; output.fps = 4; output.jpegQuality = 83;
    return output;
}

void checkPath(const CameraPath& actual, const CameraPath& expected, const std::string& context) {
    check(actual.closed == expected.closed && actual.smooth == expected.smooth, context + ": path modes");
    check(actual.keys.size() == expected.keys.size(), context + ": camera count");
    for(size_t i = 0; i < actual.keys.size(); ++i) {
        check(approx(actual.keys[i].position, expected.keys[i].position), context + ": position");
        check(sameRotation(actual.keys[i].orientation, expected.keys[i].orientation), context + ": rotation");
        check(approx(actual.keys[i].fovy, expected.keys[i].fovy), context + ": FOV");
        check(approx(actual.keys[i].secondsToNext, expected.keys[i].secondsToNext), context + ": timing");
    }
}

void checkOutput(const CameraOutputSettings& actual, const CameraOutputSettings& expected,
                 const std::string& context, bool includeOverwrite = true) {
    check(actual.width == expected.width && actual.height == expected.height &&
          actual.fps == expected.fps && actual.jpegQuality == expected.jpegQuality, context);
    if(includeOverwrite) check(actual.overwriteVideo == expected.overwriteVideo, context + ": overwrite preference");
}

void testPathSampling() {
    auto path = straightPath();
    check(approx(path.duration(), 1), "Open path duration");
    check(approx(path.sample(-1).position, path.keys.front().position), "Clamp before first camera");
    check(approx(path.sample(path.duration()).position, path.keys.back().position), "Include final camera");
    check(approx(path.sample(10).position, path.keys.back().position), "Clamp after final camera");
    check(approx(path.sample(.5f).position, {2, 4, 6}), "Linear position interpolation");
    check(approx(path.sample(.5f).fovy, 60), "FOV interpolation");
    path.keys.front().orientation = cameraAngleAxis(glm::radians(170.0f), {0, 0, 1});
    path.keys.back().orientation = cameraAngleAxis(glm::radians(-170.0f), {0, 0, 1});
    check(approx(path.sample(.5f).orientation * glm::vec3(1, 0, 0), {-1, 0, 0}),
          "Quaternion interpolation takes the short arc across 180 degrees");
    path.keys.back().orientation = -path.keys.front().orientation;
    check(sameRotation(path.sample(.5f).orientation, path.keys.front().orientation),
          "Antipodal quaternions describe a stationary rotation");

    path = straightPath();
    path.closed = true; path.keys.back().secondsToNext = 2;
    check(path.segmentCount() == 2 && approx(path.duration(), 3), "Closed path includes return segment");
    check(approx(path.sample(2).position, {2, 4, 6}), "Closed return segment interpolation");
    check(approx(path.sample(path.duration()).position, path.keys.front().position), "Closed endpoint returns to start");
    path.smooth = true;
    path.keys.push_back(path.keys.back());
    for(auto& key : path.keys) key.position = {3, -2, 1};
    for(int i = 0; i <= 20; ++i)
        check(approx(path.sample(path.duration() * i / 20).position, {3, -2, 1}),
              "Repeated smooth control points remain finite and stationary");
    CameraPath singleton; singleton.closed = true; singleton.keys.push_back(path.keys.front());
    check(singleton.segmentCount() == 0 && approx(singleton.duration(), 0), "Single camera has no segment");
    check(approx(singleton.sample(10).position, singleton.keys.front().position), "Single camera sampling");
    CameraPath empty;
    check(approx(empty.sample(0).position, {0, 0, 0}), "Empty path has a finite default pose");
}

void testSessionHistory() {
    CameraSession session;
    session.path = straightPath(); session.output = smallOutput(); session.selected = 1;
    const auto originalPath = session.path; const auto originalOutput = session.output;
    check(!session.canUndo() && !session.canRedo(), "New session has empty history");
    session.checkpoint();
    session.path.keys[0].position.x = 42; session.path.closed = true;
    session.output.width = 64; session.output.fps = 24; session.output.overwriteVideo = true;
    session.changed();
    const auto editedPath = session.path; const auto editedOutput = session.output;
    session.history(false);
    checkPath(session.path, originalPath, "Undo restores path");
    checkOutput(session.output, originalOutput, "Undo restores output settings");
    check(session.canRedo() && !session.playing, "Undo stops playback and allows redo");
    session.history(true);
    checkPath(session.path, editedPath, "Redo restores path");
    checkOutput(session.output, editedOutput, "Redo restores output settings");
    session.history(false);
    session.checkpoint(); session.path.keys.pop_back(); session.changed();
    check(!session.canRedo(), "New edit discards alternate redo future");
    session.select(0);
    check(session.validSelection() && !session.playing, "Select valid camera");
    session.select(-1); check(!session.validSelection(), "Clear selection");

    CameraSession loadedSession; loadedSession.path = originalPath; loadedSession.output = originalOutput;
    loadedSession.replaceDocument(editedPath, editedOutput);
    loadedSession.history(false);
    checkPath(loadedSession.path, originalPath, "Undo document replacement");
    checkOutput(loadedSession.output, originalOutput, "Undo replacement includes output settings");
}

void testPlayback() {
    CameraSession session; session.path = straightPath();
    session.playing = true; session.playbackSpeed = 2;
    session.update(.125f);
    check(approx(session.playhead, .25f), "Playback uses supplied delta and speed");
    session.playing = false; session.update(.5f);
    check(approx(session.playhead, .25f), "Paused playback is stationary");
    session.playing = true; session.update(1);
    check(approx(session.playhead, 1) && !session.playing, "Non-loop playback stops at final camera");
    session.loopPlayback = true; session.playing = true; session.playhead = .9f; session.playbackSpeed = 1;
    session.update(2.35f);
    check(session.playing && approx(session.playhead, .25f), "Loop handles multiple elapsed cycles");
    session.update(-1); session.update(std::numeric_limits<float>::quiet_NaN());
    check(approx(session.playhead, .25f), "Invalid frame deltas do not corrupt playback");
    session.select(1);
    check(!session.playing && !session.timelinePreview, "Selecting a camera exits timeline playback");
    session.path.keys.clear(); session.playhead = 1; session.changed();
    check(approx(session.playhead, 0) && !session.playing, "Clearing path resets playback safely");
}

void testEditingCommands() {
    CameraSession session;
    auto source = straightPath();
    check(session.add(source.keys[0], false), "Add first camera");
    check(session.add(source.keys[1], true), "Insert camera after selection");
    check(session.selected == 1 && session.path.keys.size() == 2, "Insertion selects new camera");
    session.duplicateSelected();
    check(session.selected == 2 && session.path.keys.size() == 3, "Duplicate selects copied camera");
    session.path.keys[2].position = {30, 20, 10};
    session.moveSelected(-1);
    check(session.selected == 1 && approx(session.path.keys[1].position, {30, 20, 10}), "Reordering follows selected camera");
    session.eraseSelected();
    check(session.path.keys.size() == 2 && session.validSelection(), "Deleting keeps a valid neighbor selected");
    session.history(false);
    check(session.path.keys.size() == 3 && approx(session.path.keys[1].position, {30, 20, 10}), "Undo restores deleted camera");
    session.clear();
    check(session.path.keys.empty() && !session.validSelection(), "Clear removes cameras and selection");
    session.history(false);
    check(session.path.keys.size() == 3 && session.validSelection(), "Undo clear restores usable path");
    CameraSession empty;
    empty.eraseSelected(); empty.duplicateSelected(); empty.moveSelected(1); empty.clear();
    check(!empty.canUndo(), "No-op editing commands do not add history");
}

void testJsonRoundTripAndRejection() {
    TemporaryDirectory directory; const auto file = directory.path / "path.json";
    CameraPathDocument original{straightPath(), smallOutput()};
    original.path.closed = true; original.path.smooth = true;
    saveCameraPath(file, original);
    const auto loaded = loadCameraPath(file);
    checkPath(loaded.path, original.path, "JSON round trip");
    checkOutput(loaded.output, original.output, "JSON output round trip", false);
    Json valid;
    { std::ifstream input(file); input >> valid; }
    check(valid.at("format") == "splatshop-camera-path" && valid.at("version") == 1,
          "Existing camera path format/version remain readable");
    check(valid.at("cameras").at(1).at("quaternion_xyzw").size() == 4, "Existing quaternion field layout");
    std::vector<Json> invalid;
    auto add = [&](auto change) { auto document = valid; change(document); invalid.push_back(std::move(document)); };
    add([](Json& j) { j["version"] = 99; });
    add([](Json& j) { j["cameras"][0]["position"] = Json::array({1, 2}); });
    add([](Json& j) { j["cameras"][0]["quaternion_xyzw"] = Json::array({0, 0, 0, 0}); });
    add([](Json& j) { j["cameras"][0]["fov_y_degrees"] = 180; });
    add([](Json& j) { j["cameras"][0]["seconds_to_next"] = 0; });
    add([](Json& j) { j["output"]["fps"] = 0; });
    add([](Json& j) { j["output"]["width"] = 1; });
    add([](Json& j) { j["output"]["jpeg_quality"] = 101; });
    add([](Json& j) { auto key = j["cameras"][0]; j["cameras"] = Json::array(); for(int i=0;i<513;++i) j["cameras"].push_back(key); });
    auto caller = original;
    for(size_t i = 0; i < invalid.size(); ++i) {
        writeJson(file, invalid[i]);
        expectFailure([&] { caller = loadCameraPath(file); }, "Invalid JSON must fail: " + std::to_string(i));
        checkPath(caller.path, original.path, "Failed load preserves caller path");
        checkOutput(caller.output, original.output, "Failed load preserves caller output");
    }
    { std::ofstream output(file); output << "{broken json"; }
    expectFailure([&] { caller = loadCameraPath(file); }, "Malformed JSON must fail");
    checkPath(caller.path, original.path, "Malformed load preserves caller path");
}

void testSafeSave() {
    TemporaryDirectory directory; const auto file = directory.path / "existing.json";
    CameraPathDocument original{straightPath(), smallOutput()};
    saveCameraPath(file, original); const auto before = readBytes(file);
    auto alternate = original;
    alternate.output.fps = 11;
    expectFailure([&] { saveCameraPath(file, alternate, false); }, "Exclusive save rejects existing path");
    check(readBytes(file) == before, "Exclusive save preserves existing path");
    const auto fresh = directory.path / "fresh.json";
    saveCameraPath(fresh, alternate, false);
    check(loadCameraPath(fresh).output.fps == 11, "Exclusive save writes a fresh path");
    auto invalid = original; invalid.path.keys[0].position.x = std::numeric_limits<float>::infinity();
    expectFailure([&] { saveCameraPath(file, invalid); }, "Save rejects non-finite pose");
    check(readBytes(file) == before, "Invalid save preserves existing file");
#ifdef _WIN32
    // 保留读权限但禁止删除/替换，稳定触发提交阶段失败，不依赖磁盘不足或权限配置。
    struct FileLock {
        HANDLE value;
        explicit FileLock(const fs::path& path) : value(CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {
            check(value != INVALID_HANDLE_VALUE, "Cannot lock save destination");
        }
        ~FileLock() { CloseHandle(value); }
    };
    {
        FileLock lock(file);
        auto replacement = original; replacement.path.keys[0].position.x = 123;
        expectFailure([&] { saveCameraPath(file, replacement); }, "Locked destination rejects file replacement");
    }
    check(readBytes(file) == before, "Failed final replacement preserves original bytes");
    auto replacement = original; replacement.output.fps = 60;
    saveCameraPath(file, replacement);
    check(loadCameraPath(file).output.fps == 60, "Save works after replacement failure");
#endif
}

uint32_t u32(const std::vector<uint8_t>& data, size_t offset) {
    check(offset <= data.size() && data.size() - offset >= 4, "Truncated RIFF integer");
    return uint32_t(data[offset]) | uint32_t(data[offset+1]) << 8 |
           uint32_t(data[offset+2]) << 16 | uint32_t(data[offset+3]) << 24;
}

bool fourcc(const std::vector<uint8_t>& data, size_t offset, const char* value) {
    return offset <= data.size() && data.size() - offset >= 4 &&
        std::equal(data.begin()+offset, data.begin()+offset+4, value);
}

struct Chunk { size_t header, payload, size; };

std::vector<Chunk> chunks(const std::vector<uint8_t>& data, size_t begin, size_t end) {
    check(begin <= end && end <= data.size(), "RIFF chunk bounds");
    std::vector<Chunk> result;
    while(begin < end) {
        check(end - begin >= 8, "RIFF child header is complete");
        const size_t size = u32(data, begin + 4);
        check(size <= end - begin - 8, "RIFF child payload is complete");
        result.push_back({begin, begin+8, size});
        begin += 8 + size + (size & 1u);
    }
    check(begin == end, "RIFF children and padding fill their parent");
    return result;
}

Chunk findChunk(const std::vector<uint8_t>& data, const std::vector<Chunk>& entries, const char* id,
                const char* listType = nullptr) {
    for(const auto& chunk : entries)
        if(fourcc(data, chunk.header, id) && (!listType || fourcc(data, chunk.payload, listType))) return chunk;
    throw std::runtime_error(std::string("Missing AVI chunk: ") + id + (listType ? listType : ""));
}

void checkAvi(const fs::path& file, uint32_t frameCount, const CameraOutputSettings& output) {
    const auto data = readBytes(file);
    check(fourcc(data, 0, "RIFF") && fourcc(data, 8, "AVI "), "AVI RIFF signature");
    check(u32(data, 4) == data.size() - 8, "Finalized RIFF length");
    const auto top = chunks(data, 12, data.size());
    const auto hdrl = findChunk(data, top, "LIST", "hdrl");
    const auto headers = chunks(data, hdrl.payload+4, hdrl.payload+hdrl.size);
    const auto avih = findChunk(data, headers, "avih");
    check(avih.size >= 56 && u32(data, avih.payload+16) == frameCount, "AVI total frame count");
    check(u32(data, avih.payload+32) == uint32_t(output.width) &&
          u32(data, avih.payload+36) == uint32_t(output.height), "AVI dimensions");
    const auto stream = findChunk(data, headers, "LIST", "strl");
    const auto streamHeaders = chunks(data, stream.payload+4, stream.payload+stream.size);
    const auto strh = findChunk(data, streamHeaders, "strh");
    check(fourcc(data, strh.payload, "vids") && fourcc(data, strh.payload+4, "MJPG"), "MJPEG stream");
    check(u32(data, strh.payload+20) == 1 && u32(data, strh.payload+24) == uint32_t(output.fps), "AVI frame rate");
    check(u32(data, strh.payload+32) == frameCount, "AVI stream frame count");
    const auto movi = findChunk(data, top, "LIST", "movi");
    const auto frames = chunks(data, movi.payload+4, movi.payload+movi.size);
    check(frames.size() == frameCount, "Written JPEG frame count");
    const auto index = findChunk(data, top, "idx1");
    check(index.size == frameCount * 16, "Finalized AVI index count");
    for(size_t i = 0; i < frames.size(); ++i) {
        const auto& frame = frames[i]; const auto entry = index.payload + i*16;
        check(fourcc(data, frame.header, "00dc") && fourcc(data, entry, "00dc"), "Indexed video frame type");
        check(u32(data, entry+8) + movi.payload == frame.header && u32(data, entry+12) == frame.size,
              "AVI index points to each complete frame");
        check(frame.size >= 4 && data[frame.payload] == 0xff && data[frame.payload+1] == 0xd8 &&
              data[frame.payload+frame.size-2] == 0xff && data[frame.payload+frame.size-1] == 0xd9,
              "Frame has complete JPEG start/end markers");
    }
}

void testRecording() {
    TemporaryDirectory directory;
    auto path = straightPath(); auto output = smallOutput();
    const auto original = path; const auto settings = output;
    CameraRecordingJob job; const auto file = directory.path / "complete.avi";
    job.start(file, path, output);
    check(job.active() && job.frameCount() == 0 && job.totalFrames() == 4, "Recording starts with fixed frame count");
    path.keys[0].position.x = 100; path.keys[0].secondsToNext = 200;
    output.width = 64; output.height = 64; output.fps = 120; output.jpegQuality = 10;
    check(job.width() == settings.width && job.height() == settings.height && job.quality() == settings.jpegQuality,
          "Recording freezes output dimensions and quality");
    const std::vector<uint8_t> pixels(size_t(settings.width)*settings.height*3, 128);
    for(uint32_t frame = 0; frame < 4; ++frame) {
        const float time = float(frame) / 3;
        check(approx(job.sampleTime(), time), "Recording time depends on frame index, not wall clock");
        check(approx(job.pose().position, original.sample(time).position), "Recording freezes path snapshot");
        check(job.frameCount() == frame, "Recording advances once per submitted frame");
        job.append(pixels);
    }
    check(job.completed(), "Last submitted frame completes path recording");
    check(job.stop(), "Completed AVI finalizes");
    check(!job.active() && job.frameCount() == 4, "Finalized recording retains frame count");
    checkAvi(file, 4, settings);
    const auto before = readBytes(file);
    expectFailure([&] { job.start(file, original, settings); }, "Existing video is protected by default");
    check(readBytes(file) == before, "Rejected overwrite preserves existing AVI");
    const auto partial = directory.path / "cancelled.avi";
    job.start(partial, original, settings);
    expectFailure([&] { job.append(std::vector<uint8_t>(1)); }, "Incorrect frame size is rejected");
    check(job.frameCount() == 0, "Rejected frame does not advance recording");
    job.append(pixels); job.append(pixels);
    check(!job.completed() && job.stop(), "Cancellation finalizes a partial AVI");
    check(!job.active() && job.frameCount() == 2, "Cancelled recording frame count");
    checkAvi(partial, 2, settings);
    check(job.stop(), "Repeated stop is safe");

    auto loop = original; loop.closed = true; loop.keys.back().secondsToNext = 1;
    job.start(directory.path / "loop.avi", loop, settings);
    check(job.totalFrames() == 8, "Closed recording includes return segment duration");
    for(uint32_t frame = 0; frame < 8; ++frame) {
        check(approx(job.sampleTime(), float(frame) / settings.fps), "Closed recording omits duplicate final pose");
        job.append(pixels);
    }
    check(job.completed() && job.stop(), "Closed recording finalizes");
    checkAvi(directory.path / "loop.avi", 8, settings);
}

} // namespace

int main() {
    const std::array tests{
        std::pair{"path sampling", &testPathSampling},
        std::pair{"session history", &testSessionHistory},
        std::pair{"editing commands", &testEditingCommands},
        std::pair{"playback", &testPlayback},
        std::pair{"JSON round trip/rejection", &testJsonRoundTripAndRejection},
        std::pair{"safe saving", &testSafeSave},
        std::pair{"recording and AVI finalization", &testRecording},
    };
    size_t failures = 0;
    for(const auto& [name, test] : tests) {
        try { test(); std::cout << "PASS: " << name << '\n'; }
        catch(const std::exception& error) { ++failures; std::cerr << "FAIL: " << name << ": " << error.what() << '\n'; }
    }
    return failures == 0 ? 0 : 1;
}
