#include "net/Socket.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>

#include "Log.h"
#include "Util.h"
#include "nlohmann/json.hpp"

namespace axm {

namespace {

constexpr int kConnectTimeoutMs = 15000;

struct DohProvider {
    const char* name;
    const char* host;  // TLS hostname (SNI + certificate check)
    const char* ip;    // bootstrap address, avoids needing the system resolver
    uint16_t port;
    const char* path;  // query path prefix; "<name>&type=A|AAAA" is appended
};

const DohProvider kDoh[] = {
    {"Cloudflare", "cloudflare-dns.com", "1.1.1.1", 443, "/dns-query?name="},
    {"Google", "dns.google", "8.8.8.8", 443, "/resolve?name="},
    {"Quad9", "dns.quad9.net", "9.9.9.9", 5053, "/dns-query?name="},
    {"AdGuard", "dns.adguard-dns.com", "94.140.14.14", 443, "/resolve?name="},
};

thread_local const std::atomic<bool>* t_running = nullptr;

// Waits in short slices so a shutdown request can interrupt long waits.
bool waitFd(int fd, short events, int timeoutMs) {
    uint64_t deadline = nowMs() + uint64_t(timeoutMs);
    while (true) {
        if (t_running && !t_running->load()) return false;
        uint64_t now = nowMs();
        if (now >= deadline) return false;
        pollfd p{fd, events, 0};
        int r = ::poll(&p, 1, int(std::min<uint64_t>(deadline - now, 200)));
        if (r > 0) return true;
        if (r < 0 && errno != EINTR) return false;
    }
}

bool isIpLiteral(const std::string& host) {
    in6_addr buf;
    return inet_pton(AF_INET, host.c_str(), &buf) == 1 || inet_pton(AF_INET6, host.c_str(), &buf) == 1;
}

int connectAddr(const sockaddr* sa, socklen_t len, int family, int timeoutMs, std::string& err) {
    int fd = ::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { err = strerror(errno); return -1; }
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = ::connect(fd, sa, len);
    if (r < 0 && errno != EINPROGRESS) { err = strerror(errno); ::close(fd); return -1; }
    if (r < 0) {
        if (!waitFd(fd, POLLOUT, timeoutMs)) { err = "connection timed out"; ::close(fd); return -1; }
        int soerr = 0;
        socklen_t sl = sizeof(soerr);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
        if (soerr) { err = strerror(soerr); ::close(fd); return -1; }
    }
    fcntl(fd, F_SETFL, flags);  // back to blocking; reads use poll()
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    // Bounds blocking calls that bypass poll(), e.g. the TLS handshake.
    timeval tv{30, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

int connectResolved(const std::vector<std::string>& ips, uint16_t port, int timeoutMs, std::string& err) {
    for (const auto& ip : ips) {
        sockaddr_storage ss{};
        socklen_t len;
        int family;
        auto* v4 = reinterpret_cast<sockaddr_in*>(&ss);
        auto* v6 = reinterpret_cast<sockaddr_in6*>(&ss);
        if (inet_pton(AF_INET, ip.c_str(), &v4->sin_addr) == 1) {
            v4->sin_family = AF_INET;
            v4->sin_port = htons(port);
            len = sizeof(sockaddr_in);
            family = AF_INET;
        } else if (inet_pton(AF_INET6, ip.c_str(), &v6->sin6_addr) == 1) {
            v6->sin6_family = AF_INET6;
            v6->sin6_port = htons(port);
            len = sizeof(sockaddr_in6);
            family = AF_INET6;
        } else {
            continue;
        }
        int fd = connectAddr(reinterpret_cast<sockaddr*>(&ss), len, family, timeoutMs, err);
        if (fd >= 0) return fd;
    }
    if (err.empty()) err = "no usable address";
    return -1;
}

// Minimal HTTPS GET used for DNS-over-HTTPS; verifies the server certificate.
bool httpsGet(const DohProvider& p, const std::string& path, std::string& body, std::string& err) {
    int fd = connectResolved({p.ip}, p.port, kConnectTimeoutMs, err);
    if (fd < 0) return false;
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_default_verify_paths(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    SSL* ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, p.host);
    SSL_set1_host(ssl, p.host);
    bool ok = false;
    if (SSL_connect(ssl) == 1) {
        std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + p.host +
                          "\r\nAccept: application/dns-json\r\nConnection: close\r\n\r\n";
        SSL_write(ssl, req.data(), int(req.size()));
        std::string resp;
        char buf[4096];
        while (waitFd(fd, POLLIN, 10000) || SSL_pending(ssl)) {
            int n = SSL_read(ssl, buf, sizeof(buf));
            if (n <= 0) break;
            resp.append(buf, n);
        }
        size_t hdrEnd = resp.find("\r\n\r\n");
        if (resp.rfind("HTTP/1.1 200", 0) == 0 && hdrEnd != std::string::npos) {
            body = resp.substr(hdrEnd + 4);
            // Strip chunked encoding framing if present: keep the JSON object only.
            size_t a = body.find('{'), b = body.rfind('}');
            if (a != std::string::npos && b != std::string::npos) body = body.substr(a, b - a + 1);
            ok = true;
        } else {
            err = "unexpected HTTP response";
        }
    } else {
        err = "TLS handshake / certificate verification failed";
    }
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    ::close(fd);
    return ok;
}

}  // namespace

void setAbortFlag(const std::atomic<bool>* running) { t_running = running; }

const char* dohProviderName(int provider) {
    return provider >= 0 && provider < 4 ? kDoh[provider].name : "system";
}

bool resolveDoh(const std::string& host, int provider, std::vector<std::string>& ips, std::string& err) {
    if (provider < 0 || provider > 3) { err = "invalid DoH provider"; return false; }
    const DohProvider& p = kDoh[provider];
    for (const char* type : {"A", "AAAA"}) {
        std::string body;
        if (!httpsGet(p, std::string(p.path) + host + "&type=" + type, body, err)) continue;
        try {
            auto j = nlohmann::json::parse(body);
            if (!j.contains("Answer")) continue;
            for (const auto& a : j["Answer"]) {
                int t = a.value("type", 0);
                if (t == 1 || t == 28) ips.push_back(a.value("data", ""));
            }
        } catch (const std::exception& e) {
            err = std::string("bad DoH response: ") + e.what();
        }
        if (!ips.empty()) break;
    }
    if (ips.empty() && err.empty()) err = "no records for " + host;
    return !ips.empty();
}

int tcpConnect(const std::string& host, uint16_t port, int timeoutMs, std::string& err) {
    if (isIpLiteral(host)) return connectResolved({host}, port, timeoutMs, err);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
    if (rc != 0) { err = std::string("DNS lookup failed: ") + gai_strerror(rc); return -1; }
    int fd = -1;
    for (addrinfo* ai = res; ai && fd < 0; ai = ai->ai_next)
        fd = connectAddr(ai->ai_addr, ai->ai_addrlen, ai->ai_family, timeoutMs, err);
    freeaddrinfo(res);
    return fd;
}

Connection::~Connection() { close(); }

bool Connection::open(const std::string& host, uint16_t port, bool tls, bool keepalive, const NetOptions& opts,
                      std::string& err) {
    close();
    if (!connectTcp(host, port, opts, err)) return false;
    if (keepalive) {
        int one = 1, idle = 60, intvl = 15, cnt = 4;
        setsockopt(fd_, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        setsockopt(fd_, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        setsockopt(fd_, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
        setsockopt(fd_, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    }
    if (tls && !startTls(host, err)) {
        close();
        return false;
    }
    return true;
}

bool Connection::connectTcp(const std::string& host, uint16_t port, const NetOptions& opts, std::string& err) {
    if (!opts.proxy.empty()) {
        // [user:pass@]host:port
        std::string spec = opts.proxy, user, pass;
        size_t at = spec.rfind('@');
        if (at != std::string::npos) {
            std::string cred = spec.substr(0, at);
            spec = spec.substr(at + 1);
            size_t c = cred.find(':');
            user = cred.substr(0, c);
            pass = c == std::string::npos ? "" : cred.substr(c + 1);
        }
        size_t colon = spec.rfind(':');
        if (colon == std::string::npos) { err = "bad --proxy value (expected ip:port)"; return false; }
        std::string phost = spec.substr(0, colon);
        if (!phost.empty() && phost.front() == '[') phost = phost.substr(1, phost.size() - 2);
        uint16_t pport = uint16_t(std::atoi(spec.c_str() + colon + 1));
        fd_ = tcpConnect(phost, pport, kConnectTimeoutMs, err);
        if (fd_ < 0) { err = "proxy: " + err; return false; }
        if (!socks5(host, port, user, pass, err)) { close(); return false; }
        return true;
    }
    if (opts.dohProvider >= 0 && !isIpLiteral(host)) {
        std::vector<std::string> ips;
        if (!resolveDoh(host, opts.dohProvider, ips, err)) {
            err = std::string("DNS-over-HTTPS (") + dohProviderName(opts.dohProvider) + "): " + err;
            return false;
        }
        log::debug("net", host + " resolved to " + ips[0] + " via " + dohProviderName(opts.dohProvider));
        fd_ = connectResolved(ips, port, kConnectTimeoutMs, err);
    } else {
        fd_ = tcpConnect(host, port, kConnectTimeoutMs, err);
    }
    return fd_ >= 0;
}

bool Connection::socks5(const std::string& host, uint16_t port, const std::string& user, const std::string& pass,
                        std::string& err) {
    const bool auth = !user.empty();
    uint8_t hello[4] = {5, uint8_t(auth ? 2 : 1), 0, 2};
    if (!writeAll(reinterpret_cast<char*>(hello), auth ? 4 : 3)) { err = "proxy: write failed"; return false; }
    uint8_t rep[2];
    if (!readExact(rep, 2, kConnectTimeoutMs) || rep[0] != 5) { err = "proxy: not a SOCKS5 server"; return false; }
    if (rep[1] == 2) {
        if (!auth || user.size() > 255 || pass.size() > 255) { err = "proxy: authentication required"; return false; }
        std::string a;
        a += char(1);
        a += char(user.size());
        a += user;
        a += char(pass.size());
        a += pass;
        if (!writeAll(a.data(), a.size()) || !readExact(rep, 2, kConnectTimeoutMs) || rep[1] != 0) {
            err = "proxy: authentication failed";
            return false;
        }
    } else if (rep[1] != 0) {
        err = "proxy: no acceptable auth method";
        return false;
    }
    if (host.size() > 255) { err = "proxy: hostname too long"; return false; }
    std::string req;
    req += char(5);
    req += char(1);  // CONNECT
    req += char(0);
    req += char(3);  // domain name; the proxy resolves it (no local DNS leak)
    req += char(host.size());
    req += host;
    req += char(port >> 8);
    req += char(port & 0xff);
    if (!writeAll(req.data(), req.size())) { err = "proxy: write failed"; return false; }
    uint8_t head[4];
    if (!readExact(head, 4, kConnectTimeoutMs) || head[1] != 0) {
        err = "proxy: CONNECT refused (code " + std::to_string(head[1]) + ")";
        return false;
    }
    size_t skip = head[3] == 1 ? 4 : head[3] == 4 ? 16 : 0;
    if (head[3] == 3) {
        uint8_t l;
        if (!readExact(&l, 1, kConnectTimeoutMs)) return false;
        skip = l;
    }
    std::vector<uint8_t> rest(skip + 2);
    return readExact(rest.data(), rest.size(), kConnectTimeoutMs);
}

bool Connection::startTls(const std::string& sni, std::string& err) {
    ctx_ = SSL_CTX_new(TLS_client_method());
    // Mining pools commonly use self-signed certificates, so peer verification
    // is not enforced; the certificate fingerprint is logged instead.
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_NONE, nullptr);
    ssl_ = SSL_new(ctx_);
    SSL_set_fd(ssl_, fd_);
    if (!isIpLiteral(sni)) SSL_set_tlsext_host_name(ssl_, sni.c_str());
    if (SSL_connect(ssl_) != 1) {
        char buf[256];
        ERR_error_string_n(ERR_get_error(), buf, sizeof(buf));
        err = std::string("TLS handshake failed: ") + buf;
        return false;
    }
    if (X509* cert = SSL_get1_peer_certificate(ssl_)) {
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int n = 0;
        X509_digest(cert, EVP_sha256(), md, &n);
        fingerprint_ = toHex(md, n);
        X509_free(cert);
    }
    return true;
}

void Connection::close() {
    if (ssl_) { SSL_shutdown(ssl_); SSL_free(ssl_); ssl_ = nullptr; }
    if (ctx_) { SSL_CTX_free(ctx_); ctx_ = nullptr; }
    if (fd_ >= 0) { ::shutdown(fd_, SHUT_RDWR); ::close(fd_); fd_ = -1; }
    buffer_.clear();
    fingerprint_.clear();
}

bool Connection::writeAll(const char* data, size_t len) {
    while (len > 0) {
        ssize_t n = ssl_ ? SSL_write(ssl_, data, int(len)) : ::send(fd_, data, len, MSG_NOSIGNAL);
        if (n <= 0) {
            if (!ssl_ && n < 0 && errno == EINTR) continue;
            return false;
        }
        data += n;
        len -= size_t(n);
    }
    return true;
}

bool Connection::readExact(uint8_t* data, size_t len, int timeoutMs) {
    while (len > 0) {
        if (!waitFd(fd_, POLLIN, timeoutMs)) return false;
        ssize_t n = ::recv(fd_, data, len, 0);
        if (n <= 0) return false;
        data += n;
        len -= size_t(n);
    }
    return true;
}

bool Connection::sendLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    if (fd_ < 0) return false;
    log::debug("net", "> " + line);
    std::string l = line + "\n";
    return writeAll(l.data(), l.size());
}

int Connection::readLine(std::string& line, int timeoutMs) {
    uint64_t deadline = nowMs() + uint64_t(timeoutMs);
    while (true) {
        size_t nl = buffer_.find('\n');
        if (nl != std::string::npos) {
            line = buffer_.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            buffer_.erase(0, nl + 1);
            log::debug("net", "< " + line);
            return 1;
        }
        if (buffer_.size() > (1 << 20)) return -1;  // runaway line
        if (fd_ < 0) return -1;
        bool ready = (ssl_ && SSL_pending(ssl_) > 0);
        if (!ready) {
            uint64_t now = nowMs();
            if (now >= deadline) return 0;
            if (!waitFd(fd_, POLLIN, int(deadline - now))) return 0;
        }
        char buf[8192];
        ssize_t n;
        if (ssl_) {
            n = SSL_read(ssl_, buf, sizeof(buf));
            if (n <= 0) {
                int e = SSL_get_error(ssl_, int(n));
                if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
                return -1;
            }
        } else {
            n = ::recv(fd_, buf, sizeof(buf), 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return -1;
        }
        buffer_.append(buf, size_t(n));
    }
}

}  // namespace axm
