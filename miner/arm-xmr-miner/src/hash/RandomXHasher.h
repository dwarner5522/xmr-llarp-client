#pragma once

#include <randomx.h>

#include <cstdint>
#include <string>

#include "Util.h"

namespace axm {

struct HasherOptions {
    bool hugePages = true;
    bool use1GbPages = false;
    int initThreads = 0;  // threads for the dataset build, 0 = all
    bool lightMode = false;  // never allocate the 2 GB dataset
};

// One per worker thread; the cache and 2 GB dataset are shared by all of them.
class RandomXHasher {
public:
    explicit RandomXHasher(const HasherOptions& opts);
    ~RandomXHasher();

    // Called before hashing a job; cheap unless the seed changed.
    // Returns false if the backend cannot be prepared (e.g. out of memory).
    bool setSeed(const Bytes& seed);
    // Shared lock held while a batch is hashed, so a dataset rebuild never races a hash.
    void beginBatch();
    void endBatch();

    void hash(const uint8_t* input, size_t len, uint8_t out[32]);
    // Pipelined hashing: hashFirst starts input 0; each hashNext starts the next
    // input and returns the previous input's hash; hashLast returns the final one.
    // Inputs may be overwritten after each call.
    void hashFirst(const uint8_t* input, size_t len);
    void hashNext(const uint8_t* input, size_t len, uint8_t prevOut[32]);
    void hashLast(uint8_t prevOut[32]);

    // Human-readable mode of the shared VM setup, e.g. "JIT, hardware AES, huge pages".
    static std::string describe();
    static void releaseShared();
    static bool selfTest();

private:
    HasherOptions opts_;
    randomx_vm* vm_ = nullptr;
    uint64_t epoch_ = 0;
    Bytes seed_;
    bool valid_ = false;
};

}  // namespace axm
