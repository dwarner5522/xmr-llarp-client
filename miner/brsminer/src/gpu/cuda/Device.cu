#include <cuda_runtime.h>

#include "gpu/CudaBackend.h"

namespace brs::cuda {

bool compiledIn() { return true; }

std::vector<DeviceInfo> devices(std::string& err) {
    std::vector<DeviceInfo> out;
    int n = 0;
    cudaError_t rc = cudaGetDeviceCount(&n);
    if (rc != cudaSuccess) {
        err = cudaGetErrorString(rc);
        return out;
    }
    for (int i = 0; i < n; ++i) {
        cudaDeviceProp p{};
        if (cudaGetDeviceProperties(&p, i) != cudaSuccess) continue;
        DeviceInfo d;
        d.ordinal = i;
        d.name = p.name;
        d.memory = p.totalGlobalMem;
        d.smCount = p.multiProcessorCount;
        d.major = p.major;
        d.minor = p.minor;
        char bus[32] = {0};
        if (cudaDeviceGetPCIBusId(bus, sizeof(bus), i) == cudaSuccess) d.pciBusId = bus;
        out.push_back(d);
    }
    return out;
}

}  // namespace brs::cuda
