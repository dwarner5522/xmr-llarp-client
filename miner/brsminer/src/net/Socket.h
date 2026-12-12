#pragma once

#include <openssl/ssl.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace brs {

struct NetOptions {
    std::string proxy;  // "[user:pass@]host:port" (SOCKS5), empty = direct
    int dohProvider = -1;
};

// Lets blocking network waits on the calling thread end early once *running is false.
void setAbortFlag(const std::atomic<bool>* running);

// Resolves `host` to IPv4/IPv6 address strings via DNS-over-HTTPS.
bool resolveDoh(const std::string& host, int provider, std::vector<std::string>& ips, std::string& err);
const char* dohProviderName(int provider);

// Blocking line-oriented TCP/TLS connection used by the stratum clients.
class Connection {
public:
    Connection() = default;
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    bool open(const std::string& host, uint16_t port, bool tls, bool keepalive, const NetOptions& opts,
              std::string& err);
    void close();
    bool isOpen() const { return fd_ >= 0; }

    bool sendLine(const std::string& line);
    // 1 = got a line, 0 = timeout, -1 = closed / error.
    int readLine(std::string& line, int timeoutMs);

    std::string tlsFingerprint() const { return fingerprint_; }

private:
    int fd_ = -1;
    SSL_CTX* ctx_ = nullptr;
    SSL* ssl_ = nullptr;
    std::string buffer_;
    std::string fingerprint_;
    std::mutex sendMutex_;

    bool connectTcp(const std::string& host, uint16_t port, const NetOptions& opts, std::string& err);
    bool socks5(const std::string& host, uint16_t port, const std::string& user, const std::string& pass,
                std::string& err);
    bool startTls(const std::string& sni, std::string& err);
    bool writeAll(const char* data, size_t len);
    bool readExact(uint8_t* data, size_t len, int timeoutMs);
};

// Connects a TCP socket to host:port with a timeout; returns fd or -1.
int tcpConnect(const std::string& host, uint16_t port, int timeoutMs, std::string& err);

}  // namespace brs
