// Used when BRSMiner is built without the CUDA toolkit.

#include "gpu/CudaBackend.h"

namespace brs::cuda {

bool compiledIn() { return false; }

std::vector<DeviceInfo> devices(std::string& err) {
    err = "this BRSMiner build has no CUDA support (rebuild with the CUDA toolkit installed)";
    return {};
}

std::unique_ptr<QuantusSearcher> QuantusSearcher::create(int, std::string& err) {
    err = "this BRSMiner build has no CUDA support";
    return nullptr;
}

std::unique_ptr<VerusSearcher> VerusSearcher::create(int, std::string& err) {
    err = "this BRSMiner build has no CUDA support";
    return nullptr;
}

std::unique_ptr<PearlSearcher> PearlSearcher::create(int, uint32_t, uint32_t, uint32_t, uint32_t, int, int,
                                                     std::string& err) {
    err = "this BRSMiner build has no CUDA support";
    return nullptr;
}

}  // namespace brs::cuda
