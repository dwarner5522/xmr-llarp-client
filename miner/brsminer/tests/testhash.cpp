/* Thin C wrappers so tests/mock_pool.py can verify shares. */
#include <randomx.h>
#include <string.h>
#include <yespower.h>

#include "hash/Qpow.h"
#include "hash/VerusHash.h"

extern "C" {

int brs_yespower(int version, unsigned n, unsigned r, const char *pers, const unsigned char *in, size_t len,
                 unsigned char *out) {
    yespower_params_t p;
    p.version = version == 5 ? YESPOWER_0_5 : YESPOWER_1_0;
    p.N = n;
    p.r = r;
    p.pers = (const uint8_t *)pers;
    p.perslen = pers ? strlen(pers) : 0;
    return yespower_tls(in, len, &p, (yespower_binary_t *)out);
}

static randomx_cache *cache;
static randomx_vm *vm;
static unsigned char cached_seed[32];

int brs_randomx(const unsigned char *seed, const unsigned char *in, size_t len, unsigned char *out) {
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

/* Quantus QPoW: 64-byte big-endian hash of header[32] || nonce[64]. */
int brs_qpow(const unsigned char *header, const unsigned char *nonce, unsigned char *out) {
    brs::qpow::hash(header, nonce, out);
    return 0;
}

/* VerusHash 2.2 of arbitrary data (e.g. a canonical header + solution). */
int brs_verushash(const unsigned char *data, size_t len, unsigned char *out) {
    static thread_local brs::verus::Hasher h;
    h.setVersion23(false);
    h.hash(data, len, out);
    return 0;
}

/* VerusHash for a given solution version: 2.3 from version 9, else 2.2. */
int brs_verushash_v(const unsigned char *data, size_t len, int solutionVersion, unsigned char *out) {
    static thread_local brs::verus::Hasher h;
    h.setVersion23(brs::verus::Hasher::usesV23(uint8_t(solutionVersion)));
    h.hash(data, len, out);
    return 0;
}

}  // extern "C"
