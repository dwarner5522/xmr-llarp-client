#include "hash/RandomXHasher.h"

#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

#include "Log.h"

extern "C" int randomx_use_1gb_pages;  // patch in third_party/randomx/src/virtual_memory.c

namespace axm {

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
        if (!(s.flags & RANDOMX_FLAG_JIT))
            log::warn("randomx", "No RandomX JIT for this architecture; using the interpreter (very slow)");
        if (!(s.flags & RANDOMX_FLAG_HARD_AES))
            log::warn("randomx", "CPU lacks AES instructions (ARMv8 Crypto Extensions); using software AES");
        randomx_use_1gb_pages = opts.use1GbPages ? 1 : 0;
        if (opts.hugePages) {
            s.cache = randomx_alloc_cache(randomx_flags(s.flags | RANDOMX_FLAG_LARGE_PAGES));
            if (s.cache) s.flags = randomx_flags(s.flags | RANDOMX_FLAG_LARGE_PAGES);
        }
        if (!s.cache) s.cache = randomx_alloc_cache(s.flags);
        if (!s.cache) {
            log::error("randomx", "Failed to allocate RandomX cache");
            return false;
        }
        if (opts.hugePages && !(s.flags & RANDOMX_FLAG_LARGE_PAGES))
            log::warn("randomx", "Huge pages unavailable; using regular pages with transparent huge pages "
                                 "if enabled. For best speed: sudo sysctl -w vm.nr_hugepages=1280");
    }
    if (!s.triedDataset) {
        s.triedDataset = true;
        if (opts.lightMode) {
            log::info("randomx", "Light mode requested: no 2 GB dataset, about 10x slower");
        } else {
            if (s.flags & RANDOMX_FLAG_LARGE_PAGES) s.dataset = randomx_alloc_dataset(s.flags);
            if (!s.dataset) s.dataset = randomx_alloc_dataset(randomx_flags(s.flags & ~RANDOMX_FLAG_LARGE_PAGES));
            if (!s.dataset)
                log::warn("randomx", "Could not allocate the 2 GB dataset; falling back to light mode (very slow). "
                                     "A board with 4 GB RAM or more is needed for full speed");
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
    // The shared dataset may have been re-seeded meanwhile; never hash against the wrong one.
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

std::string RandomXHasher::describe() {
    Shared& s = shared();
    std::shared_lock<std::shared_mutex> lock(s.rw);
    randomx_flags f = s.cache ? s.flags : randomx_get_flags();
    std::string d = (f & RANDOMX_FLAG_JIT) ? "JIT" : "interpreter";
    d += (f & RANDOMX_FLAG_HARD_AES) ? ", hardware AES" : ", software AES";
    if (s.cache) {
        d += (f & RANDOMX_FLAG_LARGE_PAGES) ? ", huge pages" : ", regular pages";
        d += s.dataset ? ", full dataset" : ", light mode";
    }
    return d;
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
    // Known answers from RandomX's own test suite (light mode, same VM, two keys).
    struct Vec {
        const char *key, *input, *hash;
    };
    static const Vec vecs[] = {
        {"test key 000", "This is a test", "639183aae1bf4c9a35884cb46b09cad9175f04efd7684e7262a0ac1c2f0b4e3f"},
        {"test key 000", "Lorem ipsum dolor sit amet", "300a0adb47603dedb42228ccb2b211104f4da45af709cd7547cd049e9489c969"},
        {"test key 001", "sed do eiusmod tempor incididunt ut labore et dolore magna aliqua",
         "e9ff4503201c0c2cca26d285c93ae883f9b1d30c9eb240b820756f2d5a7905fc"},
    };
    randomx_flags flags = randomx_get_flags();
    randomx_cache* cache = randomx_alloc_cache(flags);
    if (!cache) return false;
    randomx_vm* vm = nullptr;
    bool ok = true;
    std::string lastKey;
    for (const auto& v : vecs) {
        if (v.key != lastKey) {
            randomx_init_cache(cache, v.key, std::strlen(v.key));
            if (!vm) vm = randomx_create_vm(flags, cache, nullptr);
            else randomx_vm_set_cache(vm, cache);
            lastKey = v.key;
        }
        uint8_t out[32] = {0};
        if (vm) randomx_calculate_hash(vm, v.input, std::strlen(v.input), out);
        bool pass = vm && toHex(out, 32) == v.hash;
        ok = ok && pass;
        log::write(pass ? log::Level::Info : log::Level::Error, "test",
                   std::string("randomx(\"") + v.key + "\", \"" + std::string(v.input).substr(0, 20) + "\") " +
                       (pass ? "OK" : "MISMATCH"));
    }
    if (vm) randomx_destroy_vm(vm);
    randomx_release_cache(cache);
    log::write(ok ? log::Level::Notice : log::Level::Error, "test",
               std::string("RandomX self-test (") + describe() + "): " + (ok ? "all passed" : "FAILED"));
    return ok;
}

}  // namespace axm
