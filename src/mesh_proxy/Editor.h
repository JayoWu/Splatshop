#pragma once
#include <filesystem>
#include <memory>

struct SplatEditor;
struct SNSplats;
namespace mesh_proxy {
class Editor {
public:
    Editor();
    ~Editor();
    void open();
    void panel(SplatEditor&);
    void update(SplatEditor&);
    bool handleDesktopInput(SplatEditor&);
    const unsigned char* previewMask(const SNSplats*) const;
    void demo(const std::filesystem::path& recipe, bool interactiveBox=false);
    void afterRender(SplatEditor&);
    void afterGui(SplatEditor&);
private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace mesh_proxy
