#pragma once

// Shared by host code and NVRTC. Keep the integer values stable and this
// header independent of STL, GL and CUDA headers.
constexpr int TILE_SIZE_3DGS = 16;
constexpr int TILE_SIZE_PERSPCORRECT = 8;

constexpr int RENDERMODE_COLOR = 0;
constexpr int RENDERMODE_DEPTH = 1;
constexpr int RENDERMODE_TILES = 2;
constexpr int RENDERMODE_HEATMAP = 3;
constexpr int RENDERMODE_PRIMITIVES = 4;
constexpr int RENDERMODE_CORETAIL = 5;
constexpr int RENDERMODE_NORMAL = 6;
constexpr int RENDERMODE_COLOR_ASYNCMEM = 100;

constexpr int SPLATRENDERER_3DGS = 0;
constexpr int SPLATRENDERER_PERSPECTIVE_CORRECT = 1;
constexpr int SPLATRENDERER_SORT_FREE = 2;
constexpr int SPLATRENDERER_INVERSPHERE = 3;
