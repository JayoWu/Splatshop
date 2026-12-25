#pragma once

// Shared by the native editor, the runtime-compiled CUDA kernels and CPU tests.
// Each operation is a fixed XOR on a precisely defined set of rows.
namespace splat_editor {
enum class SelectionOp : unsigned { All, Clear, Invert, Delete, Keep, Restore };

#ifdef __CUDACC__
__host__ __device__
#endif
constexpr bool changesRow(SelectionOp op, bool selected, bool deleted) {
    if (deleted) return op==SelectionOp::Restore;
    switch (op) {
        case SelectionOp::All:
        case SelectionOp::Keep:   return !selected;
        case SelectionOp::Clear:
        case SelectionOp::Delete: return selected;
        case SelectionOp::Invert: return true;
        case SelectionOp::Restore: return false;
    }
    return false;
}

constexpr unsigned toggleBits(SelectionOp op, unsigned selectionBit, unsigned deletionBit) {
    switch (op) {
        case SelectionOp::Keep:
        case SelectionOp::Restore: return deletionBit;
        case SelectionOp::Delete:  return selectionBit | deletionBit;
        default: return selectionBit;
    }
}
} // namespace splat_editor
