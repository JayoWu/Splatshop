#pragma once

#include <memory>
#include <cstdint>
#include <filesystem>
#include <string>
struct CameraPathDocument;
struct CameraKeyframe;
struct CameraOutputSettings;
class CameraStudioHost;

// 界面只依赖宿主能力接口，GPU 和编辑器内部状态由适配层管理。
class CameraStudio {
public:
    explicit CameraStudio(std::unique_ptr<CameraStudioHost> host);
    ~CameraStudio();
    struct State {
        bool open, recording, playing;
        int keyframes;
        float seconds, duration;
        int selected;
        uint32_t frames, totalFrames;
        std::string recordingState;
    };
    State inspect() const;
    CameraPathDocument document() const;
    void replaceDocument(CameraPathDocument document);
    void updateKeyframe(int index, CameraKeyframe key);
    void eraseKeyframe(int index);
    void configureOutput(CameraOutputSettings output);
    void recordVideo(const std::filesystem::path& newFile);
    void stopVideo();
    void addCurrentCamera();
    void setPlayback(bool play,float seconds);
    void open();
    void close();
    void shutdown();
    bool isOpen() const;
    void update(float dt);
    bool handleDesktopInput();
    void render();
    void drawGui();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
