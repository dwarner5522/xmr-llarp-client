/* Thin C wrapper so tests/mock_pool.py can verify shares with the reference RandomX code. */
#include <randomx.h>
#include <string.h>

extern "C" {

static randomx_cache *cache;
static randomx_vm *vm;
static unsigned char cached_seed[32];

int axm_randomx(const unsigned char *seed, const unsigned char *in, size_t len, unsigned char *out) {
    randomx_flags flags = randomx_get_flags();
    if (!cache) {
        cache = randomx_alloc_cache(flags);
        if (!cache) return -1;
    }
    if (!vm || memcmp(seed, cached_seed, 32) != 0) {
        randomx_init_cache(cache, seed, 32);
        memcpy(cached_seed, seed, 32);
        if (vm) randomx_vm_set_cache(vm, cache);
        else vm = randomx_create_vm(flags, cache, NULL);
        if (!vm) return -1;
    }
    randomx_calculate_hash(vm, in, len, out);
    return 0;
}

}  // extern "C"
