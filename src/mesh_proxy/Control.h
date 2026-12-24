#pragma once
#include "Proxy.h"
#include "SelectionBox.h"
#include <cstdint>
#include <string>

namespace mesh_proxy {
// Value types shared by the editor and automation adapters. No RPC types
// or borrowed pointers into a GPU/GUI session cross this boundary.
enum class Source { Boxes, Selection, Layer };
enum class Finish { Reset, EditBoxes, Discard, Keep };
struct BoxSelection {
    std::vector<SelectionBox> boxes;
    int active=0;
    bool highlight=true;
};
struct Preview {
    Edit edit;
    Light light;
    bool fixed=true, wire=false;
};
struct Status {
    std::uint64_t request=0;
    std::string phase, message;
    Settings settings;
    BoxSelection selection;
    unsigned selected=0, vertices=0, triangles=0;
    bool ready=false;
    Preview preview;
};
} // namespace mesh_proxy
