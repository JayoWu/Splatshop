#pragma once
#include "scene/SNSplats.h"
#include <stdexcept>

// Synchronous, bounded transfers for serialization and exact, selection-only undo.
namespace gaussian_rows {
inline void checkTransfer(CUresult result) {
    if (result!=CUDA_SUCCESS) throw std::runtime_error("Could not transfer Gaussian data.");
}
template<class T> std::vector<T> read(const T* ptr,size_t count) {
    std::vector<T> values(count);
    if (count) checkTransfer(cuMemcpyDtoH(values.data(),reinterpret_cast<CUdeviceptr>(ptr),count*sizeof(T)));
    return values;
}
template<class T> void write(T* target,const std::vector<T>& data) {
    if (!data.empty()) checkTransfer(cuMemcpyHtoD(reinterpret_cast<CUdeviceptr>(target),data.data(),data.size()*sizeof(T)));
}

constexpr size_t batchSize=32768;
struct Batch {
    std::vector<vec3> position,scale;
    std::vector<vec4> rotation;
    std::vector<float> sh;
    Batch()=default;
    Batch(const GaussianData& d,size_t start,size_t n)
        : position(read(d.position+start,n)),scale(read(d.scale+start,n)),rotation(read(d.quaternion+start,n)) {
        if (d.numSHCoefficients) sh=read(d.sphericalHarmonics+start*d.numSHCoefficients,n*d.numSHCoefficients);
    }
    void upload(GaussianData& d,size_t start) const {
        write(d.position+start,position);
        write(d.scale+start,scale);
        write(d.quaternion+start,rotation);
        if (d.numSHCoefficients) write(d.sphericalHarmonics+start*d.numSHCoefficients,sh);
    }
};
} // namespace gaussian_rows
