// Minimal interface to the VerusHash 2.2 / 2.3 CLHash core (verus_clhash.cpp).
// (C) 2018 Michael Toutonghi; CLHash (C) 2017-2018 Daniel Lemire and Owen Kaser. Apache-2.0 / MIT.
#pragma once

#include <stdint.h>
#include <x86intrin.h>

// Key: VERUSKEYSIZE bytes, mutated in place while hashing; pointers to every
// mutated 16-byte entry are written to pMoveScratch (NULL-terminated) so the
// caller can restore them from the refresh copy.
enum { VERUSKEYSIZE = 1024 * 8 + (40 * 16) };

__m128i __verusclmulwithoutreduction64alignedrepeat_sv2_2(__m128i *randomsource, const __m128i buf[4], uint64_t keyMask,
                                                          __m128i **pMoveScratch);
uint64_t verusclhash_sv2_2(void *random, const unsigned char buf[64], uint64_t keyMask, __m128i **pMoveScratch);
// VerusHash 2.3 (solution version >= 9, active on mainnet since 2026-12-04).
__m128i __verusclmulwithoutreduction64alignedrepeat_sv2_3(__m128i *randomsource, const __m128i buf[4], uint64_t keyMask,
                                                          __m128i **pMoveScratch);
uint64_t verusclhash_sv2_3(void *random, const unsigned char buf[64], uint64_t keyMask, __m128i **pMoveScratch);
