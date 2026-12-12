#include "hash/YespowerHasher.h"

#include <cstring>

#include "Log.h"

namespace brs {

YespowerHasher::YespowerHasher(const AlgoInfo& algo) : pers_(algo.ypPers) {
    yespower_init_local(&local_);
    params_.version = algo.ypVersion == 5 ? YESPOWER_0_5 : YESPOWER_1_0;
    params_.N = algo.ypN;
    params_.r = algo.ypR;
    params_.pers = algo.ypPersNull ? nullptr : reinterpret_cast<const uint8_t*>(pers_.data());
    params_.perslen = algo.ypPersNull ? 0 : pers_.size();
}

YespowerHasher::~YespowerHasher() { yespower_free_local(&local_); }

void YespowerHasher::hash(const uint8_t* input, size_t len, uint8_t out[32]) {
    yespower_binary_t dst;
    if (yespower(&local_, input, len, &params_, &dst) != 0) {
        std::memset(out, 0xff, 32);  // never meets a target
        return;
    }
    std::memcpy(out, dst.uc, 32);
}

bool YespowerHasher::selfTest() {
    // Known answers from yespower-1.0.1/TESTS-OK (input bytes i*3, 80 bytes).
    struct Vec {
        int version;
        uint32_t n, r;
        const char* pers;
        const char* expect;
    };
    static const Vec vecs[] = {
        {5, 2048, 8, "Client Key", "a59fec4c4fdda16e3b1405adda66d525b68e7cadfcfe6ac066c7ad118cd80590"},
        {5, 4096, 16, "Client Key", "927e72d0ded3d80475473f40f1743c67289d453d5242d4f55af4e325e06699c5"},
        {5, 4096, 32, "WaviBanana", "3ae05abb3c5cf6f75415a92554c98d50e38ec9552cfa78373616f480b24e559f"},
        {10, 2048, 8, nullptr, "69e0e895b3df7aeeb837d71fe199e9d34f7ec46ecbca7a2c4308e51857ae9b46"},
        {10, 4096, 16, nullptr, "33fb8f063824a4a020f63dca535f5ca66ab5576468c75d1ccaac7542f76495ac"},
        {10, 2048, 32, nullptr, "d5efb813cd263e9b34540130233cbbc6a921fbff3431e5ec1a1abde2aea6ff4d"},
        {10, 1024, 32, "personality test", "1f0269acf565c49adc0ef9b8f26ab3808cdc38394a254fddeedcc3aacff6ad9d"},
    };
    uint8_t src[80];
    for (size_t i = 0; i < sizeof(src); ++i) src[i] = uint8_t(i * 3);

    bool ok = true;
    for (const auto& v : vecs) {
        AlgoInfo a = AlgoInfo::make("test", true, false, false, false, Impl::Yespower, Protocol::Bitcoin, 1.0);
        a.ypVersion = v.version;
        a.ypN = v.n;
        a.ypR = v.r;
        a.ypPersNull = v.pers == nullptr;
        a.ypPers = v.pers ? v.pers : "";
        YespowerHasher h(a);
        uint8_t out[32];
        h.hash(src, sizeof(src), out);
        bool pass = toHex(out, 32) == v.expect;
        ok = ok && pass;
        log::write(pass ? log::Level::Info : log::Level::Error, "test",
                   std::string("yespower(") + std::to_string(v.version) + ", " + std::to_string(v.n) + ", " +
                       std::to_string(v.r) + ", " + (v.pers ? v.pers : "NULL") + ") " +
                       (pass ? "OK" : "MISMATCH"));
    }
    return ok;
}

}  // namespace brs
