#include "src/mesh_proxy/Deformation.h"
#include "src/mesh_proxy/SelectionBox.h"

using namespace mesh_proxy;

// No writes to the layer. Build proxy consumes exactly this preview mask.
extern "C" __global__ void selectProxyBoxes(unsigned count, const vec3* positions,
    const unsigned* flags, unsigned deletedFlag, glm::mat4 modelToWorld, BoxQuery query,
    unsigned char* mask, unsigned* selected) {
    const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
    bool inside = false;
    if (i < count) {
        inside = !(flags[i] & deletedFlag) &&
            query.contains(vec3(modelToWorld * vec4(positions[i], 1)));
        mask[i] = inside;
    }
    unsigned votes = __ballot_sync(0xffffffffu, inside);
    if ((threadIdx.x & 31u) == 0 && votes) atomicAdd(selected, __popc(votes));
}

// Shadow receivers are the other splats in this layer. The object rows are
// overwritten by evaluateProxy immediately afterwards on the same stream.
extern "C" __global__ void castProxyShadow(unsigned count, const vec3* positions,
    const ushort4* source, ushort4* colors, const float* depth, mat3 transform,
    vec3 offset, float strength) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if (i>=count) return;
    float factor=1-strength*(1-visibility(depth,transform*positions[i]+offset));
    ushort4 c=source[i];
    colors[i]=make_ushort4(c.x*factor,c.y*factor,c.z*factor,c.w);
}

// Only the bound rows of the separate preview layer are updated. No writes
// to rest data, source layers, opacity, flags, or directional SH coefficients.
extern "C" __global__ void evaluateProxy(
    unsigned count, const Splat* splats, const Binding* bindings,
    const vec3* rest, const vec3* current, const uvec3* faces,
    const vec3* gains, const ushort4* sourceColor,
    int move, int fixedDistance, int lighting,
    vec3* positions, vec3* scales, vec4* rotations, ushort4* colors) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if (i>=count) return;
    Splat src=splats[i];
    Splat out=src;
    if (move) out=deform(src,bindings[i],faces,rest,current,fixedDistance!=0);
    unsigned row=src.index;
    positions[row]=out.mean;
    scales[row]=out.scale;
    rotations[row]=out.rotation;
    ushort4 color=sourceColor[i];
    if (lighting) {
        vec3 gain(0);
        for (int k=0;k<4;++k) {
            vec3 point=src.mean+controlOffset(src,basis(src.rotation),contour(src),k);
            for (int l=0;l<neighbors;++l) {
                Link link=bindings[i].links[k][l];
                uvec3 f=faces[link.face];
                vec3 uvw=closest(triangle(rest,f),point);
                gain+=0.25f*link.weight*at(triangle(gains,f),uvw);
            }
        }
        color.x=(unsigned short)fminf(65535.0f,gain.x*color.x);
        color.y=(unsigned short)fminf(65535.0f,gain.y*color.y);
        color.z=(unsigned short)fminf(65535.0f,gain.z*color.z);
    }
    colors[row]=color;
}
