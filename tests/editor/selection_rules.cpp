#include "editor/selection/SelectionRules.h"
#include <iostream>

int main() {
    using namespace splat_editor;
    constexpr unsigned selected=1, deleted=8;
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
