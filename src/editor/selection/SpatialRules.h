#pragma once

// Plain values only. The runtime CUDA compiler, desktop input and Editor API
// use this exact layout. Pixel coordinates are measured from the top left.
#ifdef __CUDACC__
#define SPLAT_SPATIAL_HD __host__ __device__
#else
#define SPLAT_SPATIAL_HD
#endif

namespace splat_editor {
enum class SpatialMode : unsigned { Replace, Add, Subtract, Intersect, Erase, Restore };
enum class ShapeKind : unsigned { Rectangle, Brush, Sphere };

struct ScreenPoint { float x,y; };
struct SpatialShape {
    static constexpr unsigned maxPoints=128;
    ShapeKind kind=ShapeKind::Rectangle;
    bool border=false;
    float minSplatSizePx=0;
    float radius=0;
    float centerX=0,centerY=0,centerZ=0;
    unsigned count=0;
    ScreenPoint points[maxPoints]{};
};

SPLAT_SPATIAL_HD constexpr ScreenPoint desktopPoint(float x,float y,float height) {
    return {x,height-y};
}

// No depth-buffer test. These operations select through occluders, but never
// behind the camera or beyond the closed viewport bounds.
SPLAT_SPATIAL_HD inline bool projectedCenter(float x,float y,float w,float width,float height,ScreenPoint& p) {
    if (!(w>0 && x>=-w && x<=w && y>=-w && y<=w)) return false;
    p={(.5f+.5f*x/w)*width,(.5f-.5f*y/w)*height};
    return true;
}

SPLAT_SPATIAL_HD constexpr bool insideRectangle(ScreenPoint p,ScreenPoint a,ScreenPoint b) {
    return (a.x<=b.x ? a.x<=p.x && p.x<=b.x : b.x<=p.x && p.x<=a.x) &&
           (a.y<=b.y ? a.y<=p.y && p.y<=b.y : b.y<=p.y && p.y<=a.y);
}

SPLAT_SPATIAL_HD constexpr bool insideSphere(const SpatialShape& shape,float x,float y,float z) {
    const float dx=x-shape.centerX,dy=y-shape.centerY,dz=z-shape.centerZ;
    return dx*dx+dy*dy+dz*dz<=shape.radius*shape.radius;
}

// Endpoints are relative to the hit-test point. A one-point stroke and
// adjacent duplicate samples both produce a disk.
SPLAT_SPATIAL_HD constexpr bool touchesSegment(ScreenPoint a,ScreenPoint b,float radius) {
    const float dx=b.x-a.x,dy=b.y-a.y,length2=dx*dx+dy*dy;
    const float t=length2>0 ? -(a.x*dx+a.y*dy)/length2 : 0;
    const float u=t<0 ? 0 : (t>1 ? 1 : t);
    const float x=a.x+u*dx,y=a.y+u*dy;
    return x*x+y*y<=radius*radius;
}

SPLAT_SPATIAL_HD constexpr bool selectedAfter(SpatialMode mode,bool selected,bool hit) {
    switch (mode) {
        case SpatialMode::Replace: return hit;
        case SpatialMode::Add: return selected || hit;
        case SpatialMode::Subtract:
        case SpatialMode::Restore: return selected && !hit;
        case SpatialMode::Intersect: return selected && hit;
        case SpatialMode::Erase: return selected;
    }
    return selected;
}

// A brush restore clears both deletion and any previous selection bit.
// Other tools leave even stale selection bits on soft-deleted rows untouched.
SPLAT_SPATIAL_HD constexpr unsigned spatialDelta(SpatialMode mode,unsigned flags,bool hit,
                                                unsigned selectionBit,unsigned deletionBit) {
    if (mode==SpatialMode::Restore) return hit ? flags&(selectionBit|deletionBit) : 0;
    if (flags&deletionBit) return 0;
    if (mode==SpatialMode::Erase) return hit ? deletionBit : 0;
    const bool old=flags&selectionBit;
    return old!=selectedAfter(mode,old,hit) ? selectionBit : 0;
}
} // namespace splat_editor

#undef SPLAT_SPATIAL_HD
