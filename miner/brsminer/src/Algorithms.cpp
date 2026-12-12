#include "Algorithms.h"

#include "Log.h"
#include "hash/RandomXHasher.h"
#include "hash/Qpow.h"
#include "hash/VerusHash.h"
#include "pearl/PearlEngine.h"
#include "hash/YespowerHasher.h"

#include <cstring>

namespace brs {

namespace {

constexpr bool Y = true;
constexpr bool N = false;

AlgoInfo listed(const char* name, bool c, bool g1, bool g2, bool g3) {
    return AlgoInfo::make(name, c, g1, g2, g3, Impl::None, Protocol::Bitcoin, 1.0);
}

AlgoInfo yespowerAlgo(const char* name, bool c, bool g1, bool g2, bool g3, int version, uint32_t n,
                      uint32_t r, const char* pers) {
    AlgoInfo a = AlgoInfo::make(name, c, g1, g2, g3, Impl::Yespower, Protocol::Bitcoin, 65536.0);
    a.ypVersion = version;
    a.ypN = n;
    a.ypR = r;
    a.ypPersNull = pers == nullptr;
    a.ypPers = pers ? pers : "";
    return a;
}

AlgoInfo randomxAlgo(const char* name) {
    AlgoInfo a = AlgoInfo::make(name, Y, N, N, N, Impl::RandomX, Protocol::CryptoNote, 1.0);
    return a;
}

std::vector<AlgoInfo> buildTable() {
    // Columns: CPU, GPU vendor 1, GPU vendor 2, GPU vendor 3 (as listed in the spec).
    return {
        listed("argon2d_16000", Y, N, N, N),
        listed("argon2d_dynamic", Y, Y, N, N),
        listed("argon2id_exfer", Y, Y, Y, N),
        listed("autolykos2", N, Y, Y, Y),
        listed("blake3_an", N, Y, Y, Y),
        listed("blake3_decred", N, Y, Y, Y),
        yespowerAlgo("cpupower", Y, N, N, N, 10, 2048, 32,
                     "CPUpower: The number of CPU working or available for proof-of-work mining"),
        listed("cryptonight_gpu", Y, Y, Y, Y),
        listed("cryptonight_turtle", Y, Y, Y, N),
        listed("curvehash", Y, Y, N, N),
        listed("etchash", N, Y, Y, Y),
        listed("ethash", N, Y, Y, Y),
        listed("evrprogpow", N, Y, Y, Y),
        listed("firopow", N, Y, Y, Y),
        listed("fishhash", N, Y, Y, Y),
        listed("flex", Y, N, N, N),
        listed("ghostrider", Y, N, N, N),
        listed("heavyhash", N, Y, Y, Y),
        listed("kawpow", N, Y, Y, Y),
        listed("lyra2v2_webchain", Y, Y, Y, N),
        listed("meowpow", N, Y, Y, Y),
        listed("mike", Y, N, N, N),
        listed("minotaurx", Y, N, N, N),
        listed("noid", N, Y, Y, N),
        listed("oggpow", N, Y, Y, Y),
        listed("panthera", Y, N, N, N),
        AlgoInfo::make("pearlhash", N, Y, Y, N, Impl::Pearl, Protocol::PearlObject, 1.0),
        listed("phihash", N, Y, Y, Y),
        listed("progpow_epic", N, Y, Y, Y),
        listed("progpow_zano", N, Y, Y, Y),
        listed("qhash", N, Y, Y, Y),
        AlgoInfo::make("quantus", N, Y, Y, Y, Impl::Quantus, Protocol::QuantusRpc, 1.0),
        listed("randomalpha", Y, N, N, N),
        listed("randomarq", Y, N, N, N),
        listed("randomc64", Y, N, N, N),
        listed("randomdrgx", Y, N, N, N),
        listed("randomepic", Y, N, N, N),
        listed("randomjuno", Y, N, N, N),
        listed("randompcn", Y, N, N, N),
        listed("randomscash", Y, N, N, N),
        listed("randomsnap", Y, N, N, N),
        listed("randomvirel", Y, N, N, N),
        randomxAlgo("randomx"),
        listed("randomy", Y, N, N, N),
        listed("randomyada", Y, N, N, N),
        listed("randomzqvx", Y, N, N, N),
        listed("rinhash", Y, N, N, N),
        listed("sha256d_csd", N, Y, Y, Y),
        listed("sha3t", N, Y, Y, Y),
        listed("verthash", N, Y, Y, Y),
        AlgoInfo::make("verushash", Y, Y, N, N, Impl::Verus, Protocol::VerusStratum, 1.0),
        listed("xelishashv3", Y, Y, Y, Y),
        listed("xhash", N, Y, Y, Y),
        yespowerAlgo("yescrypt", Y, Y, Y, N, 5, 2048, 8, "Client Key"),  // yescrypt 0.5 (BitZeny style)
        yespowerAlgo("yescryptr16", Y, Y, Y, N, 5, 4096, 16, "Client Key"),
        yespowerAlgo("yescryptr32", Y, Y, Y, N, 5, 4096, 32, "WaviBanana"),
        yespowerAlgo("yescryptr8", Y, Y, Y, N, 5, 2048, 8, "Client Key"),
        yespowerAlgo("yespower", Y, N, Y, N, 10, 2048, 32, nullptr),
        listed("yespower2b", Y, N, N, N),
        yespowerAlgo("yespoweradvc", Y, N, N, N, 10, 2048, 32, "Let the quest begin"),
        listed("yespowereqpay", Y, N, N, N),
        listed("yespowerinterchained", Y, N, N, N),
        yespowerAlgo("yespowerltncg", Y, N, N, N, 10, 2048, 32, "LTNCGYES"),
        listed("yespowermgpc", Y, N, N, N),
        listed("yespowermwc", Y, N, N, N),
        yespowerAlgo("yespowerr16", Y, N, N, N, 10, 4096, 16, nullptr),
        yespowerAlgo("yespowersugar", Y, N, N, N, 10, 2048, 32,
                     "Satoshi Nakamoto 31/Oct/2008 Proof-of-work is essentially one-CPU-one-vote"),
        yespowerAlgo("yespowertide", Y, N, Y, N, 10, 2048, 8, nullptr),
        yespowerAlgo("yespowerurx", Y, N, N, N, 10, 2048, 32, "UraniumX"),
    };
}

}  // namespace

const std::vector<AlgoInfo>& algorithms() {
    static const std::vector<AlgoInfo> table = buildTable();
    return table;
}

const AlgoInfo* findAlgorithm(const std::string& name) {
    std::string n = toLower(trim(name));
    for (const auto& a : algorithms())
        if (a.name == n) return &a;
    return nullptr;
}

std::unique_ptr<Hasher> createHasher(const AlgoInfo& algo, const HasherOptions& opts) {
    switch (algo.impl) {
        case Impl::Yespower: return std::make_unique<YespowerHasher>(algo);
        case Impl::RandomX: return std::make_unique<RandomXHasher>(opts);
        case Impl::Quantus:  // GPU only, see gpu/GpuMiner.cpp
        case Impl::Pearl:
        case Impl::Verus:  // custom work loop in Miner::verusWork
        case Impl::None: break;
    }
    return nullptr;
}

void shutdownHashers() { RandomXHasher::releaseShared(); }

namespace {

// Known answers generated with the official qp-poseidon-core 3.1.0 crate.
bool qpowSelfTest() {
    struct Vec {
        const char *header, *nonce, *hash;
    };
    static const Vec vecs[] = {
        {"3b3ff7ae4b07d5d4592f4d97d06b9da203cb54fe5919cdba91bce112aa298de4",
         "3fa36aa6373f9724825575917e3e529c8f66c40521093f87f467fbb2cbe6f9ba4371f700ba7bfdd26347990488ed30ee9d0432a857ad7852ce151ba19c55b7a6",
         "2def0313505115f91641744c39de9ce5f9324c96e64c6a9ae14e5b6b7fac5d35f092f61febb5e9f4ec991dc0774601f3b01f847646ab202f4802b779bd936c63"},
        {"7d39d54afc65c3e47d6171697db7c6efe06b0f395175535bb384e160f68372ae",
         "597b334bc54c02b6278f0650fc9906ac35155b6791d4372d6bd7c0d3fccb7c9857eb862f51ff0e20bcd5b291d6e5620ac0bb40b22df5b2e1e40b5f31830ec817",
         "955d4f556c8b20de422a1e8b51728b97eb096c0e36bfb920ccb2a8a724d39fedc033e2003318a8cfef4b5c1453c3eaacdf41243eaa69c3a7e6c7e17da7006142"},
    };
    bool ok = true;
    for (const auto& v : vecs) {
        Bytes h, n;
        fromHex(v.header, h);
        fromHex(v.nonce, n);
        uint8_t out[64];
        qpow::hash(h.data(), n.data(), out);
        bool pass = toHex(out, 64) == v.hash;
        ok = ok && pass;
        log::write(pass ? log::Level::Info : log::Level::Error, "test",
                   std::string("qpow(") + std::string(v.header).substr(0, 8) + "...) " + (pass ? "OK" : "MISMATCH"));
    }
    return ok;
}

// VerusHash 2.2 and 2.3: real Verus mainnet proof-of-work blocks (heights 4282802
// and 4353580), canonical header + solution as the chain hashes them; expected =
// their block hashes. The 2.3 block is also checked through the mining path.
bool verusSelfTest() {
    if (!verus::cpuSupported()) {
        log::info("test", "verushash skipped: CPU lacks AES-NI / PCLMULQDQ / AVX");
        return true;
    }
    static const char* input =
        "040001000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "0000000078ded26a000000000000000000000000000000000000000000000000000000000000000000000000fd400508"
        "000000000104000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "00000000000000000000000000000000000000000000001af5b8015c64d39ab44c60ead8317f9f5a9b6c4c55bea543d0"
        "c58fbeb483c8c0c9df901d55069bcf2332fdf89b5a5470b30fbe2a010000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000f07d3b2d00000002ba513fd78fc902";
    Bytes data;
    fromHex(input, data);
    verus::Hasher h;
    uint8_t out[32];
    h.hash(data.data(), data.size(), out);
    bool pass = toHex(out, 32) == "f8341176e5bf21febe2a8c66adcc1417b166ec8dbfeb9ef0b314050000000000";
    log::write(pass ? log::Level::Info : log::Level::Error, "test",
               std::string("verushash 2.2 (mainnet block 4282802) ") + (pass ? "OK" : "MISMATCH"));

    // Block 4353580 (solution version 9): 1487 bytes, zero except these runs.
    static const struct { size_t offset; const char* hex; } runs[] = {
        {0, "040001"},
        {100, "ebd7156b"},
        {140, "fd400509000000000104"},
        {215, "1af5b8015c64d39ab44c60ead8317f9f5a9b6c4cdf2ea916fe247bdc71d318a4eadf8c11217e39ec56996705c608f3cbfe6bb0f801"},
        {1472, "a042a6c0dac0817674e27db796f50b"},
    };
    Bytes v23(1487, 0);
    for (const auto& r : runs) {
        Bytes b;
        fromHex(r.hex, b);
        std::memcpy(v23.data() + r.offset, b.data(), b.size());
    }
    const char* want23 = "47c1f8eabdd7a75fe77a9e92109a5de4111596b45d86570aab377a0000000000";
    h.setVersion23(verus::Hasher::usesV23(v23[143]));
    h.hash(v23.data(), v23.size(), out);
    bool pass23 = toHex(out, 32) == want23;
    // Mining path: absorb all but the final counter, then hash it the way the miner does.
    uint32_t counter;
    std::memcpy(&counter, v23.data() + v23.size() - 4, 4);
    uint8_t mined[32] = {0};
    const bool prepared = h.prepare(v23.data(), v23.size()) && h.tailLength() == 15;
    const uint32_t top = prepared ? h.mineTop(11, counter, mined) : 0;
    pass23 = pass23 && prepared && toHex(mined, 32) == want23 && std::memcmp(&top, mined + 28, 4) == 0;
    h.setVersion23(false);
    log::write(pass23 ? log::Level::Info : log::Level::Error, "test",
               std::string("verushash 2.3 (mainnet block 4353580) ") + (pass23 ? "OK" : "MISMATCH"));
    return pass && pass23;
}

}  // namespace

bool runSelfTest() {
    bool ok = YespowerHasher::selfTest();
    ok = RandomXHasher::selfTest() && ok;
    ok = qpowSelfTest() && ok;
    ok = pearl::selfTest() && ok;
    ok = verusSelfTest() && ok;
    ok = gpuSelfTest() && ok;
    log::write(ok ? log::Level::Notice : log::Level::Error, "test",
               ok ? "All self-tests passed" : "Self-test FAILED");
    return ok;
}

}  // namespace brs
