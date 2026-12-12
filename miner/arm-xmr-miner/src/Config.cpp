#include "Config.h"

#include <cstdio>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace axm {

namespace {

enum class Kind {
    Flag,       // switch, no value
    Value,      // single value
    PerPool,    // per-pool value list (',' between failover pools); expanded in finalize()
};

struct Option {
    const char* name;
    const char* alias;
    Kind kind;
};

const Option kOptions[] = {
    // Algorithm (accepted for command-line compatibility with BRSMiner; RandomX only)
    {"--algorithm", "-a", Kind::Value},
    {"--algorithm-cpu", "-ac", Kind::Value},
    // Generic
    {"--api-enable", nullptr, Kind::Flag},
    {"--api-host", nullptr, Kind::Value},
    {"--api-port", nullptr, Kind::Value},
    {"--api-rig-name", nullptr, Kind::Value},
    {"--api-rig-restart-url", nullptr, Kind::Value},
    {"--api-rig-shutdown-url", nullptr, Kind::Value},
    {"--api-miner-restart-url", nullptr, Kind::Value},
    {"--background", nullptr, Kind::Flag},
    {"--benchmark", nullptr, Kind::Value},
    {"--disable-worker-watchdog", nullptr, Kind::Flag},
    {"--dns-over-https", nullptr, Kind::Value},
    {"--enable-restart-on-rejected", nullptr, Kind::Flag},
    {"--extended-log", nullptr, Kind::Flag},
    {"--forced-shutdown", nullptr, Kind::Flag},
    {"--give-up-limit", nullptr, Kind::Value},
    {"--list-devices", nullptr, Kind::Flag},
    {"--log-file", nullptr, Kind::Value},
    {"--log-file-mode", nullptr, Kind::Value},
    {"--main-pool-reconnect", nullptr, Kind::Value},
    {"--max-no-submit-responses", nullptr, Kind::Value},
    {"--max-no-share-sent", nullptr, Kind::Value},
    {"--max-rejected-shares", nullptr, Kind::Value},
    {"--miner-priority", nullptr, Kind::Value},
    {"--proxy", nullptr, Kind::Value},
    {"--retry-time", nullptr, Kind::Value},
    {"--set-console-title", nullptr, Kind::Value},
    {"--setup", nullptr, Kind::Flag},
    {"--startup-script", nullptr, Kind::Value},
    {"--self-test", nullptr, Kind::Flag},
    {"--help", "-h", Kind::Flag},
    {"--version", "-v", Kind::Flag},
    // Thermal
    {"--cpu-off-temperature", nullptr, Kind::Value},
    {"--shutdown-temperature", nullptr, Kind::Value},
    // CPU
    {"--cpu-threads", "-t", Kind::Value},
    {"--cpu-threads-percent", nullptr, Kind::Value},
    {"--cpu-threads-intensity", nullptr, Kind::Value},
    {"--cpu-threads-priority", nullptr, Kind::Value},
    {"--cpu-threads-reduce", nullptr, Kind::Value},
    {"--cpu-affinity", nullptr, Kind::Value},
    {"--cpu-cores", nullptr, Kind::Value},
    {"--disable-auto-affinity", nullptr, Kind::Flag},
    {"--disable-huge-pages", nullptr, Kind::Flag},
    {"--randomx-use-1gb-pages", nullptr, Kind::Flag},
    {"--randomx-light-mode", nullptr, Kind::Flag},
    {"--randomx-init-threads", nullptr, Kind::Value},
    // Pool
    {"--pool", "-o", Kind::PerPool},
    {"--wallet", "-u", Kind::PerPool},
    {"--worker", nullptr, Kind::PerPool},
    {"--password", "-p", Kind::PerPool},
    {"--tls", nullptr, Kind::PerPool},
    {"--nicehash", nullptr, Kind::PerPool},
    {"--job-timeout", nullptr, Kind::PerPool},
    {"--keepalive", nullptr, Kind::PerPool},
    {"--send-stales", nullptr, Kind::PerPool},
};

const Option* findOption(const std::string& arg) {
    for (const auto& o : kOptions) {
        if (arg == o.name || (o.alias && arg == o.alias)) return &o;
    }
    return nullptr;
}

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

long long toInt(const std::string& opt, const std::string& v, long long lo, long long hi) {
    std::string t = trim(v);
    char* end = nullptr;
    int base = (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) ? 16 : 10;
    long long n = std::strtoll(t.c_str(), &end, base);
    if (t.empty() || *end) throw ParseError(opt + ": '" + v + "' is not a number");
    if (n < lo || n > hi)
        throw ParseError(opt + ": " + v + " is out of range (" + std::to_string(lo) + ".." + std::to_string(hi) + ")");
    return n;
}

bool toBool(const std::string& opt, const std::string& v) {
    bool b;
    if (!parseBool(v, b)) throw ParseError(opt + ": expected true/false, got '" + v + "'");
    return b;
}

void parseHostPort(const std::string& raw, PoolConfig& p) {
    std::string s = trim(raw);
    static const char* tlsSchemes[] = {"stratum+ssl://", "stratum+tls://", "ssl://", "tls://"};
    static const char* plainSchemes[] = {"stratum+tcp://", "stratum://", "tcp://"};
    for (const char* sc : tlsSchemes) {
        if (s.rfind(sc, 0) == 0) { s = s.substr(strlen(sc)); p.tls = true; }
    }
    for (const char* sc : plainSchemes) {
        if (s.rfind(sc, 0) == 0) s = s.substr(strlen(sc));
    }
    if (!s.empty() && s.back() == '/') s.pop_back();
    size_t colon;
    if (!s.empty() && s[0] == '[') {  // [ipv6]:port
        size_t close = s.find(']');
        if (close == std::string::npos) throw ParseError("--pool: bad address '" + raw + "'");
        p.host = s.substr(1, close - 1);
        colon = close + 1;
        if (colon >= s.size() || s[colon] != ':') throw ParseError("--pool: missing port in '" + raw + "'");
    } else {
        colon = s.rfind(':');
        if (colon == std::string::npos) throw ParseError("--pool: missing port in '" + raw + "' (use address:port)");
        p.host = s.substr(0, colon);
    }
    p.port = uint16_t(toInt("--pool", s.substr(colon + 1), 1, 65535));
    if (p.host.empty()) throw ParseError("--pool: missing host in '" + raw + "'");
}

class Parser {
public:
    explicit Parser(Config& cfg) : cfg_(cfg) {}

    void handle(const Option& opt, const std::string& name, const std::string& value) {
        if (opt.kind == Kind::PerPool) {
            std::string key = name;
            if (name == "-o") key = "--pool";
            else if (name == "-u") key = "--wallet";
            else if (name == "-p") key = "--password";
            rawPool_.push_back({key, value});
        } else {
            global(name, value);
        }
    }

    void finalize() {
        auto raw = [&](const char* k) {
            std::string v;
            for (const auto& [key, val] : rawPool_)
                if (key == k) v = val;  // last one wins
            return v;
        };
        auto pools = split(raw("--pool"), ',');
        if (pools.empty()) return;  // validated later; --self-test etc. need no pool
        auto wallets = split(raw("--wallet"), ',');
        auto workers = split(raw("--worker"), ',');
        auto passwords = splitEscaped(raw("--password"), '!');
        auto tls = split(raw("--tls"), ',');
        auto nh = split(raw("--nicehash"), ',');
        auto jt = split(raw("--job-timeout"), ',');
        auto ka = split(raw("--keepalive"), ',');
        auto ss = split(raw("--send-stales"), ',');

        for (size_t i = 0; i < pools.size(); ++i) {
            PoolConfig p;
            parseHostPort(pools[i], p);
            p.wallet = trim(pick(wallets, i, ""));
            p.worker = trim(pick(workers, i, ""));
            p.password = unescape(pick(passwords, i, "x"));
            if (!tls.empty()) p.tls = toBool("--tls", pick(tls, i, "false")) || p.tls;
            if (!nh.empty()) p.nicehash = toBool("--nicehash", pick(nh, i, "false"));
            if (!jt.empty()) p.jobTimeout = int(toInt("--job-timeout", pick(jt, i, "0"), 0, 86400));
            if (!ka.empty()) p.keepalive = toBool("--keepalive", pick(ka, i, "false"));
            if (!ss.empty()) p.sendStales = toBool("--send-stales", pick(ss, i, "false"));
            cfg_.pools.push_back(p);
        }
    }

private:
    Config& cfg_;
    std::vector<std::pair<std::string, std::string>> rawPool_;

    static std::string pick(const std::vector<std::string>& list, size_t i, const std::string& def) {
        if (list.empty()) return def;
        return i < list.size() ? list[i] : list.back();
    }

    void global(const std::string& name, const std::string& v) {
        Config& c = cfg_;
        if (name == "--algorithm" || name == "-a" || name == "--algorithm-cpu" || name == "-ac") {
            std::string a = toLower(trim(v));
            if (a != "randomx" && a != "rx/0" && a != "monero" && a != "xmr")
                throw ParseError("ARM-xmr-miner only mines RandomX (rx/0); got '" + v + "'");
        }
        else if (name == "--api-enable") c.apiEnable = true;
        else if (name == "--api-host") c.apiHost = v;
        else if (name == "--api-port") c.apiPort = uint16_t(toInt(name, v, 1, 65535));
        else if (name == "--api-rig-name") c.apiRigName = v;
        else if (name == "--api-rig-restart-url") c.apiRigRestartUrl = v;
        else if (name == "--api-rig-shutdown-url") c.apiRigShutdownUrl = v;
        else if (name == "--api-miner-restart-url") c.apiMinerRestartUrl = v;
        else if (name == "--background") c.background = true;
        else if (name == "--benchmark") c.benchmarkSeconds = int(toInt(name, v, 10, 86400));
        else if (name == "--disable-worker-watchdog") c.disableWorkerWatchdog = true;
        else if (name == "--dns-over-https") c.dnsOverHttps = int(toInt(name, v, 0, 3));
        else if (name == "--enable-restart-on-rejected") c.enableRestartOnRejected = true;
        else if (name == "--extended-log") c.extendedLog = true;
        else if (name == "--forced-shutdown") c.forcedShutdown = true;
        else if (name == "--give-up-limit") c.giveUpLimit = int(toInt(name, v, 1, 1000000));
        else if (name == "--list-devices") c.listDevices = true;
        else if (name == "--log-file") c.logFile = v;
        else if (name == "--log-file-mode") c.logFileMode = int(toInt(name, v, 0, 2));
        else if (name == "--main-pool-reconnect") c.mainPoolReconnect = int(toInt(name, v, 120, 86400 * 7));
        else if (name == "--max-no-submit-responses") c.maxNoSubmitResponses = int(toInt(name, v, 1, 1000000));
        else if (name == "--max-no-share-sent") c.maxNoShareSent = int(toInt(name, v, 0, 86400 * 7));
        else if (name == "--max-rejected-shares") c.maxRejectedShares = int(toInt(name, v, 1, 1000000));
        else if (name == "--miner-priority") c.minerPriority = int(toInt(name, v, 1, 5));
        else if (name == "--proxy") c.proxy = v;
        else if (name == "--retry-time") c.retryTime = int(toInt(name, v, 1, 86400));
        else if (name == "--set-console-title") c.consoleTitle = v;
        else if (name == "--setup") c.setup = true;
        else if (name == "--startup-script") c.startupScript = v;
        else if (name == "--self-test") c.selfTest = true;
        else if (name == "--help" || name == "-h") c.help = true;
        else if (name == "--version" || name == "-v") c.version = true;
        else if (name == "--cpu-off-temperature") c.pauseTemperature = int(toInt(name, v, 30, 125));
        else if (name == "--shutdown-temperature") c.shutdownTemperature = int(toInt(name, v, 30, 150));
        else if (name == "--cpu-threads" || name == "-t") c.cpuThreads = int(toInt(name, v, 1, 4096));
        else if (name == "--cpu-threads-percent") c.cpuThreadsPercent = int(toInt(name, v, 1, 100));
        else if (name == "--cpu-threads-intensity") {
            c.cpuIntensity = int(toInt(name, v, 1, 4));
            if (c.cpuIntensity == 3) throw ParseError(name + ": allowed values are 1, 2 or 4");
        }
        else if (name == "--cpu-threads-priority") c.cpuThreadPriority = int(toInt(name, v, 1, 5));
        else if (name == "--cpu-threads-reduce") c.cpuThreadsReduce = int(toInt(name, v, 0, 4096));
        else if (name == "--cpu-affinity") c.cpuAffinity = uint64_t(toInt(name, v, 1, INT64_MAX));
        else if (name == "--cpu-cores") {
            std::string s = toLower(trim(v));
            if (s == "all") c.cores = CoreSet::All;
            else if (s == "big") c.cores = CoreSet::Big;
            else if (s == "little") c.cores = CoreSet::Little;
            else throw ParseError(name + ": expected all, big or little, got '" + v + "'");
        }
        else if (name == "--disable-auto-affinity") c.disableAutoAffinity = true;
        else if (name == "--disable-huge-pages") c.disableHugePages = true;
        else if (name == "--randomx-use-1gb-pages") c.randomx1GbPages = true;
        else if (name == "--randomx-light-mode") c.randomxLightMode = true;
        else if (name == "--randomx-init-threads") c.randomxInitThreads = int(toInt(name, v, 1, 4096));
    }
};

}  // namespace

bool parseCommandLine(int argc, char** argv, Config& cfg, std::string& error) {
    Parser parser(cfg);
    try {
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            cfg.originalArgs.push_back(arg);
            std::string value;
            bool inlineValue = false;
            size_t eq = arg.find('=');
            if (arg.rfind("--", 0) == 0 && eq != std::string::npos) {
                value = arg.substr(eq + 1);
                arg = arg.substr(0, eq);
                inlineValue = true;
            }
            const Option* opt = findOption(arg);
            if (!opt) throw ParseError("unknown option '" + arg + "' (see --help)");
            bool needsValue = opt->kind != Kind::Flag;
            if (needsValue && !inlineValue) {
                if (i + 1 >= argc) throw ParseError(arg + " requires a value");
                value = argv[++i];
                cfg.originalArgs.push_back(value);
            } else if (!needsValue && inlineValue) {
                throw ParseError(arg + " does not take a value");
            }
            parser.handle(*opt, arg, value);
        }
        parser.finalize();
    } catch (const ParseError& e) {
        error = e.what();
        return false;
    }
    return true;
}

void printUsage() {
    std::printf(
        "ARM-xmr-miner %s - RandomX (Monero) CPU miner for ARM64 boards such as the Orange Pi 5\n\n"
        "Usage: arm-xmr-miner --pool <host:port> --wallet <XMR address> [options]\n\n"
        "Pool (',' separates failover pools, in order):\n"
        "  -o,  --pool <host:port[,..]>   pool address(es); stratum+ssl:// enables TLS\n"
        "  -u,  --wallet <addr[,..]>      wallet address(es)\n"
        "       --worker <name[,..]>      worker / rig id\n"
        "  -p,  --password <pw[!..]>      pool password(s), '!' between pools, escape #!\n"
        "       --tls <true|false[,..]>   use TLS\n"
        "       --nicehash, --keepalive, --send-stales <true|false[,..]>\n"
        "       --job-timeout <sec>\n"
        "  -a,  --algorithm randomx       optional; RandomX is the only algorithm\n\n"
        "CPU:\n"
        "  -t,  --cpu-threads <n>         worker threads (default: one per selected core)\n"
        "       --cpu-cores <all|big|little>  big.LITTLE core selection (default: all)\n"
        "       --cpu-affinity <mask>     explicit CPU mask, e.g. 0xF0 = CPUs 4-7\n"
        "       --cpu-threads-percent <1-100>, --cpu-threads-reduce <n>\n"
        "       --cpu-threads-intensity <1|2|4>, --cpu-threads-priority <1-5>\n"
        "       --disable-auto-affinity, --disable-huge-pages, --randomx-use-1gb-pages\n"
        "       --randomx-init-threads <n>  threads for the 2 GB dataset build (default: all)\n"
        "       --randomx-light-mode        no 2 GB dataset (boards with < 4 GB RAM; much slower)\n\n"
        "Thermal:\n"
        "       --cpu-off-temperature <C>   pause mining at this SoC temperature, resume 5 C lower\n"
        "       --shutdown-temperature <C>  power the board off at this temperature (root)\n\n"
        "Connection & reliability:\n"
        "       --give-up-limit <n>, --retry-time <sec>, --main-pool-reconnect <sec>\n"
        "       --max-rejected-shares <n>, --enable-restart-on-rejected\n"
        "       --max-no-submit-responses <n>, --max-no-share-sent <sec>\n"
        "       --disable-worker-watchdog, --forced-shutdown\n"
        "       --proxy <[user:pass@]ip:port>   SOCKS5 proxy\n"
        "       --dns-over-https <0-3>          0 Cloudflare, 1 Google, 2 Quad9, 3 AdGuard\n\n"
        "API:\n"
        "       --api-enable, --api-port <port> (21550), --api-host <ip> (127.0.0.1)\n"
        "       --api-rig-name <name>, --api-miner-restart-url <secret>\n"
        "       --api-rig-restart-url <secret>, --api-rig-shutdown-url <secret>\n\n"
        "General:\n"
        "       --benchmark <sec>   offline hashrate test (no pool needed)\n"
        "       --self-test         RandomX known-answer test\n"
        "       --list-devices      show the CPU topology, sensors and memory setup\n"
        "       --setup             interactive start-script generator\n"
        "       --log-file <file>, --log-file-mode <0|1|2>, --extended-log\n"
        "       --background, --miner-priority <1-5>, --set-console-title <title>\n"
        "       --startup-script <file>\n\n"
        "All TIME values are in seconds. See README.md for the full reference.\n",
        AXM_VERSION);
}

}  // namespace axm
