#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "Config.h"
#include "nlohmann/json.hpp"

namespace axm {

// Statistics & control HTTP API: JSON at "/", HTML dashboard at "/stats",
// plus optional secret control URLs.
class ApiServer {
public:
    struct Handlers {
        std::function<nlohmann::json()> stats;
        std::function<void()> restartMiner;
        std::function<void()> rebootRig;
        std::function<void()> shutdownRig;
    };

    ApiServer(const Config& cfg, Handlers handlers);
    ~ApiServer();

    bool start(std::string& err);
    void stop();

private:
    const Config& cfg_;
    Handlers h_;
    int listenFd_ = -1;
    std::thread thread_;
    std::atomic<bool> running_{false};

    void run();
    void serve(int fd);
};

}  // namespace axm
