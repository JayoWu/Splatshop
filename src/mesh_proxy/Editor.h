#pragma once
#include <filesystem>
#include <memory>

struct SplatEditor;
namespace mesh_proxy {
class Editor {
public:
    Editor();
    ~Editor();
    void open();
    void panel(SplatEditor&);
    void update(SplatEditor&);
    void demo(const std::filesystem::path& recipe);
    void afterRender(SplatEditor&);
private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace mesh_proxy
