#include "hash/VerusWork.h"

#include <algorithm>
#include <cstring>

#include "hash/VerusHash.h"

namespace brs::verus {

void buildWork(const Job& job, uint32_t round, Work& w) {
    const Bytes& sol = job.solution;
    const bool canonical = sol[0] >= 7 && sol[5] > 0;
    w.v23 = Hasher::usesV23(sol[0]);
    w.n1 = job.extranonce.size();

    w.header = job.blob;
    uint8_t* nonce = w.header.data() + 108;
    std::memcpy(nonce + std::max<size_t>(20, w.n1), &round, 4);

    std::memset(w.space, 0, sizeof(w.space));
    if (canonical) {
        std::memcpy(w.space, nonce, 7);
        std::memcpy(w.space + 7, nonce + 20, 4);
    }

    w.data.clear();
    w.data.reserve(140 + 3 + sol.size());
    w.data.insert(w.data.end(), w.header.begin(), w.header.end());
    w.data.push_back(0xfd);
    w.data.push_back(uint8_t(sol.size()));
    w.data.push_back(uint8_t(sol.size() >> 8));
    w.data.insert(w.data.end(), sol.begin(), sol.end());
    std::memcpy(w.data.data() + w.data.size() - 15, w.space, 15);
    if (canonical) {
        std::memset(w.data.data() + 4, 0, 96);       // hashPrevBlock, hashMerkleRoot, hashFinalSaplingRoot
        std::memset(w.data.data() + 104, 0, 4);      // nBits
        std::memset(w.data.data() + 108, 0, 32);     // nNonce
        std::memset(w.data.data() + 143 + 8, 0, 64); // descriptor hashPrevMMRRoot, hashBlockMMRRoot
    }
}

Share makeShare(const Job& job, const Work& w, uint32_t counter, const uint8_t hash[32]) {
    Share s;
    s.block = job.block;
    s.jobSeq = job.seq;
    s.jobId = job.jobId;
    s.ntime = job.ntime;
    s.nonceHex = toHex(w.header.data() + 108 + w.n1, 32 - w.n1);
    Bytes solution = job.solution;  // the pool's template, untouched except for the nonce space
    uint8_t space[15];
    std::memcpy(space, w.space, 15);
    std::memcpy(space + 11, &counter, 4);
    std::memcpy(solution.data() + solution.size() - 15, space, 15);
    const uint8_t compactSize[3] = {0xfd, uint8_t(solution.size()), uint8_t(solution.size() >> 8)};
    s.solutionHex = toHex(compactSize, 3) + toHex(solution);
    U256 diff1;
    diff1.w[3] = 0x0f0f0f0000000000ULL;
    const double hv = U256::fromLE(hash).toDouble();
    s.difficulty = hv > 0 ? diff1.toDouble() / hv : 0;
    std::memcpy(s.hash, hash, 32);
    return s;
}

}  // namespace brs::verus
