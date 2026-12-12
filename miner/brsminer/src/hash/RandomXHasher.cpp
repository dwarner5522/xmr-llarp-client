#include "hash/RandomXHasher.h"

#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

#include "Log.h"

extern "C" int randomx_use_1gb_pages;  // BRSMiner patch in third_party/randomx

namespace brs {

namespace {

// Cache + dataset shared by every RandomX worker thread.
struct Shared {
    std::shared_mutex rw;  // workers hold shared while hashing; rebuilds hold exclusive
    std::mutex vmCreate;
    randomx_cache* cache = nullptr;
    randomx_dataset* dataset = nullptr;
    randomx_flags flags = RANDOMX_FLAG_DEFAULT;
    bool triedDataset = false;
    Bytes seed;
    uint64_t epoch = 0;  // bumps on each successful re-seed
};

Shared& shared() {
    static Shared s;
    return s;
}

void initDataset(randomx_dataset* ds, randomx_cache* cache, int threads) {
    unsigned long total = randomx_dataset_item_count();
    if (threads <= 0) threads = int(std::thread::hardware_concurrency());
    if (threads <= 0) threads = 1;
    std::vector<std::thread> pool;
    unsigned long per = total / threads;
    for (int i = 0; i < threads; ++i) {
        unsigned long start = per * i;
        unsigned long count = (i == threads - 1) ? total - start : per;
        pool.emplace_back([=] { randomx_init_dataset(ds, cache, start, count); });
    }
    for (auto& t : pool) t.join();
}

// Must be called with the exclusive lock held.
bool reseed(Shared& s, const Bytes& seed, const HasherOptions& opts) {
    if (!s.cache) {
        s.flags = randomx_get_flags();
        randomx_use_1gb_pages = opts.use1GbPages ? 1 : 0;
        if (opts.hugePages) {
            s.cache = randomx_alloc_cache(s.flags | RANDOMX_FLAG_LARGE_PAGES);
            if (s.cache) s.flags = randomx_flags(s.flags | RANDOMX_FLAG_LARGE_PAGES);
        }
        if (!s.cache) s.cache = randomx_alloc_cache(s.flags);
        if (!s.cache) {
            log::error("randomx", "Failed to allocate RandomX cache");
            return false;
        }
        if (opts.hugePages && !(s.flags & RANDOMX_FLAG_LARGE_PAGES))
            log::warn("randomx", "Huge pages unavailable; using regular pages (slower). "
                                 "Try: sudo sysctl -w vm.nr_hugepages=1280");
    }
    if (!s.triedDataset) {
        s.triedDataset = true;
        if (opts.lightMode) {  // xmr-llarp-client (from ARM-xmr-miner)
            log::info("randomx", "Light mode requested: no 2 GB dataset, about 10x slower");
        } else {
            if (s.flags & RANDOMX_FLAG_LARGE_PAGES) s.dataset = randomx_alloc_dataset(s.flags);
            if (!s.dataset) s.dataset = randomx_alloc_dataset(randomx_flags(s.flags & ~RANDOMX_FLAG_LARGE_PAGES));
            if (!s.dataset)
                log::warn("randomx", "Could not allocate the 2 GB dataset; falling back to light mode (very slow)");
        }
    }

    uint64_t t0 = nowMs();
    randomx_init_cache(s.cache, seed.data(), seed.size());
    if (s.dataset) initDataset(s.dataset, s.cache, opts.initThreads);
    s.seed = seed;
    ++s.epoch;
    log::info("randomx", "Dataset ready for seed " + toHex(seed).substr(0, 16) + "... in " +
                             std::to_string(nowMs() - t0) + " ms" + (s.dataset ? "" : " (light mode)"));
    return true;
}

}  // namespace

RandomXHasher::RandomXHasher(const HasherOptions& opts) : opts_(opts) {}

RandomXHasher::~RandomXHasher() {
    if (vm_) randomx_destroy_vm(vm_);
}

bool RandomXHasher::setSeed(const Bytes& seed) {
    Shared& s = shared();
    bool current;
    {
        std::shared_lock<std::shared_mutex> lock(s.rw);
        current = s.seed == seed;
    }
    if (!current) {
        std::unique_lock<std::shared_mutex> lock(s.rw);
        if (s.seed != seed && !reseed(s, seed, opts_)) return false;
    }
    seed_ = seed;
    std::shared_lock<std::shared_mutex> lock(s.rw);
    if (!vm_) {
        std::lock_guard<std::mutex> g(s.vmCreate);
        randomx_flags f = randomx_flags(s.flags | (s.dataset ? RANDOMX_FLAG_FULL_MEM : RANDOMX_FLAG_DEFAULT));
        vm_ = randomx_create_vm(f, s.dataset ? nullptr : s.cache, s.dataset);
        if (!vm_ && (f & RANDOMX_FLAG_LARGE_PAGES))
            vm_ = randomx_create_vm(randomx_flags(f & ~RANDOMX_FLAG_LARGE_PAGES), s.dataset ? nullptr : s.cache, s.dataset);
        if (!vm_) {
            log::error("randomx", "Failed to create RandomX VM");
            return false;
        }
        epoch_ = s.epoch;
    } else if (epoch_ != s.epoch) {
        if (!s.dataset) randomx_vm_set_cache(vm_, s.cache);
        epoch_ = s.epoch;
    }
    return true;
}

void RandomXHasher::beginBatch() {
    shared().rw.lock_shared();
    // Another block may have re-seeded the shared dataset; never hash against the wrong one.
    valid_ = shared().seed == seed_;
}
void RandomXHasher::endBatch() { shared().rw.unlock_shared(); }

void RandomXHasher::hash(const uint8_t* input, size_t len, uint8_t out[32]) {
    if (!vm_ || !valid_) {
        std::memset(out, 0xff, 32);
        return;
    }
    randomx_calculate_hash(vm_, input, len, out);
}

// Pipelined variants: while the VM finishes one input it already hashes the
// next input's header into its seed state, overlapping the two.
void RandomXHasher::hashFirst(const uint8_t* input, size_t len) {
    if (vm_ && valid_) randomx_calculate_hash_first(vm_, input, len);
}

void RandomXHasher::hashNext(const uint8_t* input, size_t len, uint8_t prevOut[32]) {
    if (!vm_ || !valid_) {
        std::memset(prevOut, 0xff, 32);
        return;
    }
    randomx_calculate_hash_next(vm_, input, len, prevOut);
}

void RandomXHasher::hashLast(uint8_t prevOut[32]) {
    if (!vm_ || !valid_) {
        std::memset(prevOut, 0xff, 32);
        return;
    }
    randomx_calculate_hash_last(vm_, prevOut);
}

void RandomXHasher::releaseShared() {
    Shared& s = shared();
    std::unique_lock<std::shared_mutex> lock(s.rw);
    if (s.dataset) randomx_release_dataset(s.dataset);
    if (s.cache) randomx_release_cache(s.cache);
    s.dataset = nullptr;
    s.cache = nullptr;
    s.seed.clear();
}

bool RandomXHasher::selfTest() {
    // Known answer from RandomX's own test suite (light mode).
    randomx_flags flags = randomx_get_flags();
    randomx_cache* cache = randomx_alloc_cache(flags);
    if (!cache) return false;
    const char key[] = "test key 000";
    const char input[] = "This is a test";
    randomx_init_cache(cache, key, sizeof(key) - 1);
    randomx_vm* vm = randomx_create_vm(flags, cache, nullptr);
    uint8_t out[32] = {0};
    if (vm) randomx_calculate_hash(vm, input, sizeof(input) - 1, out);
    bool ok = vm && toHex(out, 32) == "639183aae1bf4c9a35884cb46b09cad9175f04efd7684e7262a0ac1c2f0b4e3f";
    if (vm) randomx_destroy_vm(vm);
    randomx_release_cache(cache);
    log::write(ok ? log::Level::Info : log::Level::Error, "test",
               std::string("randomx(\"test key 000\", \"This is a test\") ") + (ok ? "OK" : "MISMATCH"));
    return ok;
}

}  // namespace brs
