#include "editor/selection/SelectionRules.h"
#include "editor/selection/SpatialRules.h"
#include <iostream>

int main() {
    using namespace splat_editor;
    constexpr unsigned selected=1, deleted=8;
    static_assert(desktopPoint(9,12,100).y==88);
    static_assert(insideRectangle({4,6},{9,6},{4,3})); // reverse drag, inclusive edge
    static_assert(!insideRectangle({10,4},{9,6},{4,3}));
    static_assert(touchesSegment({-10,1},{10,1},1)); // continuous, tangent
    static_assert(touchesSegment({3,4},{3,4},5));   // disk
    static_assert(!touchesSegment({1,1},{3,3},1)); // segment, not infinite line
    SpatialShape sphere{};
    sphere.kind=ShapeKind::Sphere;
    sphere.radius=5;
    sphere.centerX=2;
    if (!insideSphere(sphere,2,3,4) || insideSphere(sphere,3,3,4)) return 1;
    ScreenPoint px{};
    if (!projectedCenter(-1,1,1,200,100,px) || px.x!=0 || px.y!=0 ||
        !projectedCenter(1,-1,1,200,100,px) || px.x!=200 || px.y!=100 ||
        projectedCenter(0,0,-1,200,100,px) || projectedCenter(0,0,0,200,100,px) ||
        projectedCenter(1.1f,0,1,200,100,px)) return 1;

    // First four entries miss, last four hit. Cover stale selection bits,
    // erasing selected rows and restoring both bits in one gesture.
    constexpr unsigned spatial[][8]={
        {0,0,8,9, 1,1,8,9}, {0,1,8,9, 1,1,8,9}, {0,1,8,9, 0,0,8,9},
        {0,0,8,9, 0,1,8,9}, {0,1,8,9, 8,9,8,9}, {0,1,8,9, 0,0,0,0}
    };
    for (auto mode:{SpatialMode::Replace,SpatialMode::Add,SpatialMode::Subtract,SpatialMode::Intersect,
                    SpatialMode::Erase,SpatialMode::Restore}) {
        for (unsigned i=0;i<8;++i) {
            const unsigned original=0x80000010u|(i&1)|((i&2)<<2);
            const auto delta=spatialDelta(mode,original,i>=4,selected,deleted);
            const unsigned expected=0x80000010u|spatial[unsigned(mode)][i];
            if ((original^delta)!=expected || (expected^delta)!=original) return 1;
        }
    }
    // Columns: live, live selected, deleted, deleted with a stale selection bit.
    constexpr unsigned after[][4]={
        {1,1,8,9}, {0,0,8,9}, {1,0,8,9}, {0,8,8,9}, {8,1,8,9}, {0,1,0,1}
    };
    for (auto op:{SelectionOp::All,SelectionOp::Clear,SelectionOp::Invert,SelectionOp::Delete,
                  SelectionOp::Keep,SelectionOp::Restore}) {
        for (unsigned value=0;value<64;++value) {
            const unsigned original=value|0x80000000u;
            const unsigned column=(value&selected)+2*((value&deleted)!=0);
            const unsigned expected=(original&~(selected|deleted))|after[unsigned(op)][column];
            const auto change=changesRow(op,value&selected,value&deleted);
            const auto delta=change ? toggleBits(op,selected,deleted) : 0;
            if ((original^delta)!=expected || (expected^delta)!=original || change!=(original!=expected)) {
                std::cerr << "Unexpected selection delta at op " << unsigned(op) << " flags " << value;
                return 1;
            }
        }
    }
}
