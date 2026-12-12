#include "Api.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "Log.h"

namespace brs {

namespace {

const char* kStatsPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>BRSMiner Stats</title>
<style>
:root{--bg:#f6f7f9;--fg:#1d2330;--muted:#667085;--card:#fff;--line:#e4e7ec;--ok:#12805c;--bad:#c4320a}
@media (prefers-color-scheme:dark){:root{--bg:#0f1218;--fg:#e6e9ef;--muted:#98a2b3;--card:#171b23;--line:#2a303c;--ok:#3ccb8f;--bad:#ff7a59}}
body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,sans-serif}
main{max-width:980px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:0 0 4px}.sub{color:var(--muted);margin-bottom:16px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:12px;margin-bottom:16px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px}
.k{color:var(--muted);font-size:12px}.v{font-size:20px;font-variant-numeric:tabular-nums}
table{width:100%;border-collapse:collapse;background:var(--card);border:1px solid var(--line);border-radius:10px;overflow:hidden;margin-bottom:16px}
th,td{text-align:left;padding:8px 10px;border-bottom:1px solid var(--line);font-variant-numeric:tabular-nums}
th{color:var(--muted);font-weight:500;font-size:12px}.ok{color:var(--ok)}.bad{color:var(--bad)}
.wrap{overflow-x:auto}
</style></head><body><main>
<h1>BRSMiner</h1><div class="sub" id="sub">loading...</div>
<div class="grid" id="cards"></div>
<div class="wrap"><table id="algos"></table></div>
<div class="wrap"><table id="gpus"></table></div>
<div class="wrap"><table id="threads"></table></div>
</main><script>
function hr(h){const u=['H/s','KH/s','MH/s','GH/s'];let i=0;while(h>=1000&&i<3){h/=1000;i++}return h.toFixed(2)+' '+u[i]}
function up(s){const d=Math.floor(s/86400),h=Math.floor(s%86400/3600),m=Math.floor(s%3600/60);return (d?d+'d ':'')+h+'h '+m+'m'}
function esc(s){return String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function load(){try{const r=await fetch('/');const j=await r.json();
document.getElementById('sub').textContent=(j.rig_name||'rig')+' · v'+j.version+' · up '+up(j.uptime)+' · dev fee '+j.dev_fee+'%';
let acc=0,rej=0;j.algorithms.forEach(a=>{acc+=a.shares.accepted;rej+=a.shares.rejected});
document.getElementById('cards').innerHTML=[['Hashrate (60s)',hr(j.hashrate.total_60s)],['Accepted',acc],['Rejected',rej],['CPU threads',j.cpu.threads],['GPUs',j.gpu.length]]
.map(c=>'<div class="card"><div class="k">'+c[0]+'</div><div class="v">'+c[1]+'</div></div>').join('');
document.getElementById('algos').innerHTML='<tr><th>Algorithm</th><th>Pool</th><th>Status</th><th>Hashrate</th><th>Difficulty</th><th>Acc / Rej / Stale</th></tr>'+
j.algorithms.map(a=>'<tr><td>'+esc(a.name)+'</td><td>'+esc(a.pool.url)+'</td><td class="'+(a.pool.connected?'ok':'bad')+'">'+(a.pool.connected?'connected':'offline')+'</td><td>'+hr(a.hashrate_60s)+'</td><td>'+a.pool.difficulty.toPrecision(5)+'</td><td>'+a.shares.accepted+' / '+a.shares.rejected+' / '+a.shares.stale+'</td></tr>').join('');
document.getElementById('gpus').innerHTML=j.gpu.length?'<tr><th>GPU</th><th>Name</th><th>Algorithm</th><th>10s</th><th>60s</th><th>Temp</th><th>Power</th><th>Fan</th></tr>'+
j.gpu.map(g=>'<tr><td>'+g.id+'</td><td>'+esc(g.name)+'</td><td>'+esc(g.paused?'paused (temp)':(g.algorithm||'idle'))+'</td><td>'+hr(g.hashrate_10s)+'</td><td>'+hr(g.hashrate_60s)+'</td><td>'+(g.temperature<0?'-':g.temperature+' C')+'</td><td>'+(g.power<0?'-':g.power+' W')+'</td><td>'+(g.fan<0?'-':g.fan+'%')+'</td></tr>').join(''):'';
document.getElementById('threads').innerHTML=j.cpu.thread_list.length===0?'':'<tr><th>Thread</th><th>CPU</th><th>Algorithm</th><th>10s</th><th>60s</th></tr>'+
j.cpu.thread_list.map(t=>'<tr><td>'+t.id+'</td><td>'+(t.cpu<0?'-':t.cpu)+'</td><td>'+esc(t.algorithm||'idle')+'</td><td>'+hr(t.hashrate_10s)+'</td><td>'+hr(t.hashrate_60s)+'</td></tr>').join('');
}catch(e){document.getElementById('sub').textContent='API unreachable'}}
load();setInterval(load,5000);
</script></body></html>)HTML";

void reply(int fd, int code, const char* status, const char* type, const std::string& body) {
    std::string r = "HTTP/1.1 " + std::to_string(code) + " " + status + "\r\nContent-Type: " + type +
                    "\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + body;
    const char* p = r.data();
    size_t left = r.size();
    while (left > 0) {
        ssize_t n = ::send(fd, p, left, MSG_NOSIGNAL);
        if (n <= 0) break;
        p += n;
        left -= size_t(n);
    }
}

bool matchesSecret(const std::string& path, const std::string& secret) {
    if (secret.empty()) return false;
    std::string s = secret[0] == '/' ? secret : "/" + secret;
    return path == s;
}

}  // namespace

ApiServer::ApiServer(const Config& cfg, Handlers handlers) : cfg_(cfg), h_(std::move(handlers)) {}

ApiServer::~ApiServer() { stop(); }

bool ApiServer::start(std::string& err) {
    sockaddr_storage ss{};
    socklen_t len;
    auto* v4 = reinterpret_cast<sockaddr_in*>(&ss);
    auto* v6 = reinterpret_cast<sockaddr_in6*>(&ss);
    int family;
    if (inet_pton(AF_INET, cfg_.apiHost.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(cfg_.apiPort);
        len = sizeof(*v4);
        family = AF_INET;
    } else if (inet_pton(AF_INET6, cfg_.apiHost.c_str(), &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(cfg_.apiPort);
        len = sizeof(*v6);
        family = AF_INET6;
    } else {
        err = "invalid --api-host '" + cfg_.apiHost + "' (use an IP address)";
        return false;
    }
    listenFd_ = ::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (::bind(listenFd_, reinterpret_cast<sockaddr*>(&ss), len) != 0 || ::listen(listenFd_, 16) != 0) {
        err = std::string("cannot listen on ") + cfg_.apiHost + ":" + std::to_string(cfg_.apiPort) + ": " +
              strerror(errno);
        ::close(listenFd_);
        listenFd_ = -1;
        return false;
    }
    running_ = true;
    thread_ = std::thread([this] { run(); });
    log::info("api", "API listening on http://" + cfg_.apiHost + ":" + std::to_string(cfg_.apiPort) +
                         " (JSON at /, dashboard at /stats)");
    if (cfg_.apiHost != "127.0.0.1" && cfg_.apiHost != "::1" &&
        (!cfg_.apiRigRestartUrl.empty() || !cfg_.apiRigShutdownUrl.empty() || !cfg_.apiMinerRestartUrl.empty()))
        log::warn("api", "Control URLs are reachable from the network; keep them secret");
    return true;
}

void ApiServer::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    if (listenFd_ >= 0) ::close(listenFd_);
    listenFd_ = -1;
}

void ApiServer::run() {
    while (running_) {
        pollfd p{listenFd_, POLLIN, 0};
        if (::poll(&p, 1, 250) <= 0) continue;
        int fd = ::accept4(listenFd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        serve(fd);
        ::close(fd);
    }
}

void ApiServer::serve(int fd) {
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 2000) <= 0) return;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return;
        req.append(buf, size_t(n));
    }
    size_t sp1 = req.find(' ');
    size_t sp2 = req.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        reply(fd, 400, "Bad Request", "text/plain", "bad request\n");
        return;
    }
    std::string method = req.substr(0, sp1);
    std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);
    if (method != "GET" && method != "HEAD") {
        reply(fd, 405, "Method Not Allowed", "text/plain", "method not allowed\n");
        return;
    }

    if (path == "/" || path == "/json") {
        reply(fd, 200, "OK", "application/json", h_.stats().dump(2));
    } else if (path == "/stats") {
        reply(fd, 200, "OK", "text/html; charset=utf-8", kStatsPage);
    } else if (matchesSecret(path, cfg_.apiMinerRestartUrl)) {
        reply(fd, 200, "OK", "text/plain", "restarting miner\n");
        log::notice("api", "Miner restart requested via API");
        if (h_.restartMiner) h_.restartMiner();
    } else if (matchesSecret(path, cfg_.apiRigRestartUrl)) {
        reply(fd, 200, "OK", "text/plain", "rebooting rig\n");
        log::notice("api", "Rig reboot requested via API");
        if (h_.rebootRig) h_.rebootRig();
    } else if (matchesSecret(path, cfg_.apiRigShutdownUrl)) {
        reply(fd, 200, "OK", "text/plain", "shutting down rig\n");
        log::notice("api", "Rig shutdown requested via API");
        if (h_.shutdownRig) h_.shutdownRig();
    } else {
        reply(fd, 404, "Not Found", "text/plain", "not found\n");
    }
}

}  // namespace brs
