#pragma once

#include <randomx.h>

#include <cstdint>

#include "Algorithms.h"

namespace brs {

class RandomXHasher : public Hasher {
public:
    explicit RandomXHasher(const HasherOptions& opts);
    ~RandomXHasher() override;

    bool setSeed(const Bytes& seed) override;
    void hash(const uint8_t* input, size_t len, uint8_t out[32]) override;
    void beginBatch() override;
    void endBatch() override;
    bool pipelined() const override { return true; }
    void hashFirst(const uint8_t* input, size_t len) override;
    void hashNext(const uint8_t* input, size_t len, uint8_t prevOut[32]) override;
    void hashLast(uint8_t prevOut[32]) override;

    static void releaseShared();
    static bool selfTest();

private:
    HasherOptions opts_;
    randomx_vm* vm_ = nullptr;
    uint64_t epoch_ = 0;
    Bytes seed_;
    bool valid_ = false;
};

}  // namespace brs
