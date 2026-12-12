#pragma once

#include <yespower.h>

#include "Algorithms.h"

namespace brs {

class YespowerHasher : public Hasher {
public:
    explicit YespowerHasher(const AlgoInfo& algo);
    ~YespowerHasher() override;

    void hash(const uint8_t* input, size_t len, uint8_t out[32]) override;

    static bool selfTest();

private:
    yespower_local_t local_;
    yespower_params_t params_;
    std::string pers_;
};

}  // namespace brs
