#pragma once
#include <cuda.h>
#include <stdexcept>
#include <vector>

namespace mesh_proxy {
inline void checkProxyCuda(CUresult code) {
    if (code==CUDA_SUCCESS) return;
    const char* text=nullptr;
    cuGetErrorString(code,&text);
    throw std::runtime_error(text?text:"CUDA error in Mesh Proxy");
}
template<class T> std::vector<T> download(const T* buffer,size_t count) {
    std::vector<T> values(count);
    checkProxyCuda(cuMemcpyDtoH(values.data(),reinterpret_cast<CUdeviceptr>(buffer),count*sizeof(T)));
    return values;
}
struct BufferGPU {
    CUdeviceptr ptr=0;
    size_t bytes=0;
    BufferGPU()=default;
    BufferGPU(const BufferGPU&)=delete;
    BufferGPU& operator=(const BufferGPU&)=delete;
    ~BufferGPU() { if (ptr) cuMemFree(ptr); }
    void allocate(size_t size) {
        if (!ptr) { checkProxyCuda(cuMemAlloc(&ptr,size)); bytes=size; }
        if (size!=bytes) throw std::logic_error("Proxy size changed");
    }
    template<class T> void upload(const std::vector<T>& values) {
        allocate(values.size()*sizeof(T));
        checkProxyCuda(cuMemcpyHtoD(ptr,values.data(),bytes));
    }
};
} // namespace mesh_proxy
