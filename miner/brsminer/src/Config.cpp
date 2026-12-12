#include "Config.h"

#include <cstdio>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>

namespace brs {

namespace {

enum class Kind {
    Flag,       // global switch, no value
    Value,      // global value
    Algo,       // starts one or more algorithm blocks
    PerAlgo,    // value list distributed across the current algorithm group (sep ';')
    PerPool,    // per-pool value list; stored raw and expanded in finalize()
    GpuValue,   // GPU / OC option with a value, kept verbatim
    GpuFlag,    // GPU / OC switch, kept verbatim
};

struct Option {
    const char* name;
    const char* alias;
    Kind kind;
};

const Option kOptions[] = {
    // Algorithm selection
    {"--algorithm", "-a", Kind::Algo},
    {"--algorithm-gpu", "-ag", Kind::Algo},
    {"--algorithm-cpu", "-ac", Kind::Algo},
    // Generic
    {"--api-enable", nullptr, Kind::Flag},
    {"--api-host", nullptr, Kind::Value},
    {"--api-port", nullptr, Kind::Value},
    {"--api-rig-name", nullptr, Kind::Value},
    {"--api-rig-restart-url", nullptr, Kind::Value},
    {"--api-rig-shutdown-url", nullptr, Kind::Value},
    {"--api-miner-restart-url", nullptr, Kind::Value},
    {"--autotune-no-load", nullptr, Kind::GpuFlag},
    {"--autolykos2-preload", nullptr, Kind::GpuFlag},
    {"--background", nullptr, Kind::Flag},
    {"--busy-wait-recheck", nullptr, Kind::PerAlgo},
    {"--disable-cpu", nullptr, Kind::Flag},
    {"--disable-gpu", nullptr, Kind::Flag},
    {"--disable-gpu-nvidia", nullptr, Kind::Flag},
    {"--disable-gpu-amd", nullptr, Kind::Flag},
    {"--disable-gpu-intel", nullptr, Kind::Flag},
    {"--enable-igpu", nullptr, Kind::Flag},
    {"--disable-gpu-dual-kernels", nullptr, Kind::GpuFlag},
    {"--disable-extranonce-subscribe", nullptr, Kind::Flag},
    {"--disable-worker-watchdog", nullptr, Kind::Flag},
    {"--dns-over-https", nullptr, Kind::Value},
    {"--enable-restart-on-rejected", nullptr, Kind::Flag},
    {"--enable-workers-ramp-up", nullptr, Kind::GpuFlag},
    {"--extended-log", nullptr, Kind::Flag},
    {"--forced-shutdown", nullptr, Kind::Flag},
    {"--give-up-limit", nullptr, Kind::Value},
    {"--gpu-errors-alert", nullptr, Kind::Value},
    {"--gpu-sensors-disable", nullptr, Kind::Flag},
    {"--list-algorithms", nullptr, Kind::Flag},
    {"--list-devices", nullptr, Kind::Flag},
    {"--log-file", nullptr, Kind::Value},
    {"--log-file-mode", nullptr, Kind::Value},
    {"--main-pool-reconnect", nullptr, Kind::Value},
    {"--max-no-submit-responses", nullptr, Kind::Value},
    {"--max-no-share-sent", nullptr, Kind::Value},
    {"--max-rejected-shares", nullptr, Kind::Value},
    {"--miner-priority", nullptr, Kind::Value},
    {"--proxy", nullptr, Kind::Value},
    {"--randomx-use-1gb-pages", nullptr, Kind::Flag},
    {"--reboot-script-gpu-watchdog", nullptr, Kind::Value},
    {"--retry-time", nullptr, Kind::Value},
    {"--set-compute-mode", nullptr, Kind::Flag},
    {"--set-console-title", nullptr, Kind::Value},
    {"--setup", nullptr, Kind::Flag},
    {"--startup-script", nullptr, Kind::Value},
    {"--shutdown-temperature", nullptr, Kind::Value},
    {"--verthash-dat-path", nullptr, Kind::Value},
    {"--self-test", nullptr, Kind::Flag},
    {"--pearl-tune", nullptr, Kind::Flag},
    {"--pearl-tune-step", nullptr, Kind::Value},
    {"--pearl-tune-max", nullptr, Kind::Value},
    {"--pearl-tune-time", nullptr, Kind::Value},
    {"--pearl-tune-mem-step", nullptr, Kind::Value},
    {"--pearl-tune-mem-min", nullptr, Kind::Value},
    {"--pearl-tune-worker", nullptr, Kind::Value},  // internal: one benchmark step, run by --pearl-tune
    {"--help", "-h", Kind::Flag},
    {"--version", "-v", Kind::Flag},
    // CPU
    {"--cpu-threads", "-t", Kind::PerAlgo},
    {"--cpu-threads-percent", nullptr, Kind::PerAlgo},
    {"--cpu-threads-intensity", nullptr, Kind::PerAlgo},
    {"--cpu-threads-priority", nullptr, Kind::PerAlgo},
    {"--cpu-threads-reduce", nullptr, Kind::PerAlgo},
    {"--cpu-affinity", nullptr, Kind::PerAlgo},
    {"--cpu-numa-bind", nullptr, Kind::PerAlgo},
    {"--disable-auto-affinity", nullptr, Kind::Flag},
    {"--disable-huge-pages", nullptr, Kind::Flag},
    {"--randomx-light-mode", nullptr, Kind::Flag},
    {"--disable-msr-tweaks", nullptr, Kind::Flag},
    {"--force-msr-tweaks", nullptr, Kind::Flag},
    {"--msr-use-preset", nullptr, Kind::Value},
    {"--msr-use-tweaks", nullptr, Kind::Value},
    {"--disable-numa-binding", nullptr, Kind::Flag},
    // GPU
    {"--gpu-id", nullptr, Kind::GpuValue},
    {"--gpu-intensity", nullptr, Kind::GpuValue},
    {"--gpu-extra-config", nullptr, Kind::GpuValue},
    {"--gpu-off-temperature", nullptr, Kind::GpuValue},
    {"--gpu-table-slow-build", nullptr, Kind::GpuFlag},
    {"--gpu-dual-max-loss", nullptr, Kind::GpuValue},
    {"--gpu-disable-interleaving", nullptr, Kind::GpuFlag},
    // GPU OC
    {"--gpu-disable-oc", nullptr, Kind::GpuFlag},
    {"--gpu-reset-oc", nullptr, Kind::GpuFlag},
    {"--gpu-cclock0", nullptr, Kind::GpuValue},
    {"--gpu-cclock1", nullptr, Kind::GpuValue},
    {"--gpu-mclock0", nullptr, Kind::GpuValue},
    {"--gpu-mclock1", nullptr, Kind::GpuValue},
    {"--gpu-coffset0", nullptr, Kind::GpuValue},
    {"--gpu-coffset1", nullptr, Kind::GpuValue},
    {"--gpu-moffset0", nullptr, Kind::GpuValue},
    {"--gpu-moffset1", nullptr, Kind::GpuValue},
    {"--gpu-plimit0", nullptr, Kind::GpuValue},
    {"--gpu-plimit1", nullptr, Kind::GpuValue},
    {"--gpu-fan0", nullptr, Kind::GpuValue},
    {"--gpu-fan1", nullptr, Kind::GpuValue},
    {"--a0-oc-script", nullptr, Kind::GpuValue},
    {"--a1-oc-script", nullptr, Kind::GpuValue},
    {"--oc-coffset-delayed", nullptr, Kind::GpuFlag},
    {"--oc-delay", nullptr, Kind::GpuValue},
    // Pool
    {"--pool", "-o", Kind::PerPool},
    {"--wallet", "-u", Kind::PerPool},
    {"--worker", nullptr, Kind::PerPool},
    {"--password", "-p", Kind::PerPool},
    {"--diff-factor", nullptr, Kind::PerPool},
    {"--tls", nullptr, Kind::PerPool},
    {"--esm", nullptr, Kind::PerPool},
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

double toDouble(const std::string& opt, const std::string& v, double lo, double hi) {
    std::string t = trim(v);
    char* end = nullptr;
    double d = std::strtod(t.c_str(), &end);
    if (t.empty() || *end) throw ParseError(opt + ": '" + v + "' is not a number");
    if (d < lo || d > hi) throw ParseError(opt + ": " + v + " is out of range");
    return d;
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
        switch (opt.kind) {
            case Kind::Algo: startAlgorithms(name, value); break;
            case Kind::PerAlgo: perAlgo(name, value); break;
            case Kind::PerPool: perPool(name, value); break;
            case Kind::GpuValue:
            case Kind::GpuFlag: cfg_.gpuOptions[name] = value; break;
            case Kind::Flag:
            case Kind::Value: global(name, value); break;
        }
    }

    void finalize() {
        if (cfg_.algoStyleCombined && cfg_.algoStyleSplit)
            throw ParseError("use either --algorithm or --algorithm-cpu/--algorithm-gpu, not both");
        if (cfg_.blocks.size() > 4) throw ParseError("at most 4 algorithms can be mined at the same time");
        for (auto& b : cfg_.blocks) expandPools(b);
    }

private:
    Config& cfg_;
    std::vector<size_t> group_;  // block indices created by the most recent algorithm option

    void startAlgorithms(const std::string& name, const std::string& value) {
        Device dev = Device::Any;
        if (name == "--algorithm-cpu" || name == "-ac") { dev = Device::Cpu; cfg_.algoStyleSplit = true; }
        else if (name == "--algorithm-gpu" || name == "-ag") { dev = Device::Gpu; cfg_.algoStyleSplit = true; }
        else cfg_.algoStyleCombined = true;

        group_.clear();
        for (const auto& n : split(value, ';')) {
            const AlgoInfo* a = findAlgorithm(n);
            if (!a) throw ParseError("unknown algorithm '" + n + "' (see --list-algorithms)");
            AlgoBlock b;
            b.algo = a;
            b.device = dev;
            b.index = int(cfg_.blocks.size());
            cfg_.blocks.push_back(b);
            group_.push_back(cfg_.blocks.size() - 1);
        }
        if (group_.empty()) throw ParseError(name + ": no algorithm given");
    }

    // Distribute a ';'-separated list across the current algorithm group.
    std::vector<std::pair<AlgoBlock*, std::string>> distribute(const std::string& name, const std::string& value,
                                                               bool escaped) {
        if (group_.empty())
            throw ParseError(name + " must come after the --algorithm option it applies to (parameter order matters)");
        auto parts = escaped ? splitEscaped(value, ';') : split(value, ';');
        if (parts.empty()) parts.push_back("");
        if (parts.size() != 1 && parts.size() != group_.size())
            throw ParseError(name + ": " + std::to_string(parts.size()) + " values for " +
                             std::to_string(group_.size()) + " algorithms");
        std::vector<std::pair<AlgoBlock*, std::string>> out;
        for (size_t i = 0; i < group_.size(); ++i)
            out.emplace_back(&cfg_.blocks[group_[i]], parts.size() == 1 ? parts[0] : parts[i]);
        return out;
    }

    void perAlgo(const std::string& name, const std::string& value) {
        // A few CPU options are also accepted before any algorithm, applying to all blocks.
        if (group_.empty()) throw ParseError(name + " must come after an --algorithm option");
        for (auto& [b, v] : distribute(name, value, false)) {
            if (name == "--cpu-threads" || name == "-t") b->cpuThreads = int(toInt(name, v, 1, 4096));
            else if (name == "--cpu-threads-percent") b->cpuThreadsPercent = int(toInt(name, v, 1, 100));
            else if (name == "--cpu-threads-intensity") {
                b->cpuIntensity = int(toInt(name, split(v, ',').empty() ? v : split(v, ',')[0], 1, 4));
                if (b->cpuIntensity == 3) throw ParseError(name + ": allowed values are 1, 2 or 4");
            } else if (name == "--cpu-threads-priority") b->cpuThreadPriority = int(toInt(name, v, 1, 5));
            else if (name == "--cpu-threads-reduce") b->cpuThreadsReduce = int(toInt(name, v, 0, 4096));
            else if (name == "--cpu-affinity") b->cpuAffinity = uint64_t(toInt(name, v, 1, INT64_MAX));
            else if (name == "--cpu-numa-bind") b->cpuNumaNode = int(toInt(name, v, 0, 1023));
            else if (name == "--busy-wait-recheck") b->busyWaitRecheck = toDouble(name, v, 0.01, 0.99);
        }
    }

    void perPool(const std::string& name, const std::string& value) {
        std::string key = name;
        if (name == "-o") key = "--pool";
        else if (name == "-u") key = "--wallet";
        else if (name == "-p") key = "--password";
        for (auto& [b, v] : distribute(name, value, key == "--password")) b->rawPool[key] = v;
    }

    static std::string pick(const std::vector<std::string>& list, size_t i, const std::string& def) {
        if (list.empty()) return def;
        return i < list.size() ? list[i] : list.back();
    }

    void expandPools(AlgoBlock& b) {
        auto raw = [&](const char* k) {
            auto it = b.rawPool.find(k);
            return it == b.rawPool.end() ? std::string() : it->second;
        };
        auto pools = split(raw("--pool"), ',');
        if (pools.empty()) throw ParseError("algorithm '" + b.algo->name + "' has no --pool");
        auto wallets = split(raw("--wallet"), ',');
        if (wallets.empty()) throw ParseError("algorithm '" + b.algo->name + "' has no --wallet");
        auto workers = split(raw("--worker"), ',');
        auto passwords = splitEscaped(raw("--password"), '!');
        auto diff = split(raw("--diff-factor"), ',');
        auto tls = split(raw("--tls"), ',');
        auto esm = split(raw("--esm"), ',');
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
            if (!diff.empty()) p.diffFactor = toDouble("--diff-factor", pick(diff, i, "1"), 1e-9, 1e18);
            if (!tls.empty()) p.tls = toBool("--tls", pick(tls, i, "false")) || p.tls;
            if (!esm.empty()) p.esm = int(toInt("--esm", pick(esm, i, "1"), 0, 2));
            if (!nh.empty()) p.nicehash = toBool("--nicehash", pick(nh, i, "false"));
            if (!jt.empty()) p.jobTimeout = int(toInt("--job-timeout", pick(jt, i, "0"), 0, 86400));
            if (!ka.empty()) p.keepalive = toBool("--keepalive", pick(ka, i, "false"));
            if (!ss.empty()) p.sendStales = toBool("--send-stales", pick(ss, i, "false"));
            b.pools.push_back(p);
        }
    }

    void global(const std::string& name, const std::string& v) {
        Config& c = cfg_;
        if (name == "--api-enable") c.apiEnable = true;
        else if (name == "--api-host") c.apiHost = v;
        else if (name == "--api-port") c.apiPort = uint16_t(toInt(name, v, 1, 65535));
        else if (name == "--api-rig-name") c.apiRigName = v;
        else if (name == "--api-rig-restart-url") c.apiRigRestartUrl = v;
        else if (name == "--api-rig-shutdown-url") c.apiRigShutdownUrl = v;
        else if (name == "--api-miner-restart-url") c.apiMinerRestartUrl = v;
        else if (name == "--background") c.background = true;
        else if (name == "--disable-cpu") c.disableCpu = true;
        else if (name == "--disable-gpu") c.disableGpu = true;
        else if (name.rfind("--disable-gpu-", 0) == 0) c.disabledGpuVendors.push_back(name.substr(14));
        else if (name == "--enable-igpu") c.enableIgpu = true;
        else if (name == "--disable-extranonce-subscribe") c.disableExtranonceSubscribe = true;
        else if (name == "--disable-worker-watchdog") c.disableWorkerWatchdog = true;
        else if (name == "--dns-over-https") c.dnsOverHttps = int(toInt(name, v, 0, 3));
        else if (name == "--enable-restart-on-rejected") c.enableRestartOnRejected = true;
        else if (name == "--extended-log") c.extendedLog = true;
        else if (name == "--forced-shutdown") c.forcedShutdown = true;
        else if (name == "--give-up-limit") c.giveUpLimit = int(toInt(name, v, 1, 1000000));
        else if (name == "--gpu-errors-alert") c.gpuErrorsAlert = int(toInt(name, v, 0, 1000000));
        else if (name == "--gpu-sensors-disable") c.gpuSensorsDisable = true;
        else if (name == "--list-algorithms") c.listAlgorithms = true;
        else if (name == "--list-devices") c.listDevices = true;
        else if (name == "--log-file") c.logFile = v;
        else if (name == "--log-file-mode") c.logFileMode = int(toInt(name, v, 0, 2));
        else if (name == "--main-pool-reconnect") c.mainPoolReconnect = int(toInt(name, v, 120, 86400 * 7));
        else if (name == "--max-no-submit-responses") c.maxNoSubmitResponses = int(toInt(name, v, 1, 1000000));
        else if (name == "--max-no-share-sent") c.maxNoShareSent = int(toInt(name, v, 0, 86400 * 7));
        else if (name == "--max-rejected-shares") c.maxRejectedShares = int(toInt(name, v, 1, 1000000));
        else if (name == "--miner-priority") c.minerPriority = int(toInt(name, v, 1, 5));
        else if (name == "--proxy") c.proxy = v;
        else if (name == "--randomx-use-1gb-pages") c.randomx1GbPages = true;
        else if (name == "--reboot-script-gpu-watchdog") c.rebootScriptGpuWatchdog = v;
        else if (name == "--retry-time") c.retryTime = int(toInt(name, v, 1, 86400));
        else if (name == "--set-compute-mode") c.setComputeMode = true;
        else if (name == "--set-console-title") c.consoleTitle = v;
        else if (name == "--setup") c.setup = true;
        else if (name == "--startup-script") c.startupScript = v;
        else if (name == "--shutdown-temperature") c.shutdownTemperature = int(toInt(name, v, 1, 150));
        else if (name == "--verthash-dat-path") c.verthashDatPath = v;
        else if (name == "--self-test") c.selfTest = true;
        else if (name == "--pearl-tune") c.pearlTune = true;
        else if (name == "--pearl-tune-step") c.pearlTuneStep = int(toInt(name, v, 5, 500));
        else if (name == "--pearl-tune-max") c.pearlTuneMax = int(toInt(name, v, 0, 2000));
        else if (name == "--pearl-tune-time") c.pearlTuneTime = int(toInt(name, v, 30, 3600));
        else if (name == "--pearl-tune-mem-step") c.pearlTuneMemStep = int(toInt(name, v, 0, 5000));
        else if (name == "--pearl-tune-mem-min") c.pearlTuneMemMin = int(toInt(name, v, -10000, 0));
        else if (name == "--pearl-tune-worker") c.pearlTuneWorker = int(toInt(name, v, 10, 7200));
        else if (name == "--help" || name == "-h") c.help = true;
        else if (name == "--version" || name == "-v") c.version = true;
        else if (name == "--disable-auto-affinity") c.disableAutoAffinity = true;
        else if (name == "--disable-huge-pages") c.disableHugePages = true;
        else if (name == "--randomx-light-mode") c.randomxLightMode = true;
        else if (name == "--disable-msr-tweaks") c.disableMsrTweaks = true;
        else if (name == "--force-msr-tweaks") c.forceMsrTweaks = true;
        else if (name == "--msr-use-preset") c.msrPreset = int(toInt(name, v, 0, 3));
        else if (name == "--msr-use-tweaks") c.msrTweaks = int(toInt(name, v, 0, 4));
        else if (name == "--disable-numa-binding") c.disableNumaBinding = true;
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
            bool needsValue = opt->kind != Kind::Flag && opt->kind != Kind::GpuFlag;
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
        "BRSMiner %s - multi-algorithm CPU/GPU miner, 0%% developer fee on every algorithm\n\n"
        "Usage: brsminer --algorithm <algo> --pool <host:port> --wallet <address> [options]\n\n"
        "Algorithms & pools (parameter order matters; each pool option binds to the\n"
        "algorithm declared before it; ';' separates algorithms, ',' separates pools):\n"
        "  -a,  --algorithm <a[;b]>       algorithm(s) to mine\n"
        "  -ac, --algorithm-cpu <a[;b]>   CPU-only algorithm(s)\n"
        "  -ag, --algorithm-gpu <a[;b]>   GPU-only algorithm(s)\n"
        "  -o,  --pool <host:port[,..]>   pool address(es), failover order\n"
        "  -u,  --wallet <addr[,..]>      wallet address(es)\n"
        "       --worker <name[,..]>      worker / rig id\n"
        "  -p,  --password <pw[!..]>      pool password(s), '!' between pools, escape #; #!\n"
        "       --tls <true|false[,..]>   use TLS (also: stratum+ssl:// prefix)\n"
        "       --nicehash, --keepalive, --send-stales <true|false[,..]>\n"
        "       --esm <0|1|2>, --diff-factor <n>, --job-timeout <sec>\n\n"
        "CPU:\n"
        "  -t,  --cpu-threads <n>         worker threads (default: auto)\n"
        "       --cpu-threads-percent <1-100>, --cpu-threads-reduce <n>\n"
        "       --cpu-threads-intensity <1|2|4>, --cpu-threads-priority <1-5>\n"
        "       --cpu-affinity <mask>, --cpu-numa-bind <node>\n"
        "       --disable-auto-affinity, --disable-numa-binding, --disable-huge-pages\n"
        "       --randomx-use-1gb-pages\n"
        "       --randomx-light-mode        no 2 GB dataset (much slower; for low-memory machines)\n"
        "       --disable-msr-tweaks, --force-msr-tweaks, --msr-use-preset <0-3>, --msr-use-tweaks <0-4>\n\n"
        "GPU (NVIDIA, CUDA; quantus and pearlhash):\n"
        "       --gpu-id <0,1,..>               CUDA device ids from --list-devices\n"
        "       --gpu-intensity <1-31|raw>      quantus batch length (x10 ms) or raw nonce count\n"
        "       --gpu-off-temperature <C[,..]>  pause a GPU at this temperature\n"
        "       --gpu-plimit0 <W>, --gpu-cclock0 <MHz>, --gpu-mclock0 <MHz>, --gpu-coffset0 <MHz>,\n"
        "       --gpu-moffset0 <MHz>, --gpu-fan0 <%%>  overclocking via NVML (root), restored on exit\n"
        "       --gpu-extra-config pearl:m=131072:n=32768  Pearl matrix sizes\n"
        "       --pearl-tune                    find the best Pearl clock offsets (root; no pool needed)\n"
        "       --pearl-tune-step <MHz> (25), --pearl-tune-max <MHz> (400), --pearl-tune-time <sec> (90)\n"
        "       --pearl-tune-mem-step <MHz> (500, 0 = keep memory), --pearl-tune-mem-min <MHz> (-2000)\n"
        "       --disable-gpu, --disable-gpu-nvidia, --gpu-reset-oc, --gpu-disable-oc\n\n"
        "Connection & reliability:\n"
        "       --give-up-limit <n>, --retry-time <sec>, --main-pool-reconnect <sec>\n"
        "       --max-rejected-shares <n>, --enable-restart-on-rejected\n"
        "       --max-no-submit-responses <n>, --max-no-share-sent <sec>\n"
        "       --disable-extranonce-subscribe, --disable-worker-watchdog\n"
        "       --proxy <[user:pass@]ip:port>   SOCKS5 proxy\n"
        "       --dns-over-https <0-3>          0 Cloudflare, 1 Google, 2 Quad9, 3 AdGuard\n\n"
        "API:\n"
        "       --api-enable, --api-port <port> (21550), --api-host <ip> (127.0.0.1)\n"
        "       --api-rig-name <name>, --api-miner-restart-url <secret>\n"
        "       --api-rig-restart-url <secret>, --api-rig-shutdown-url <secret>\n\n"
        "General:\n"
        "       --list-algorithms, --list-devices, --setup, --self-test\n"
        "       --log-file <file>, --log-file-mode <0|1|2>, --extended-log\n"
        "       --background, --miner-priority <1-5>, --set-console-title <title>\n"
        "       --startup-script <file>, --forced-shutdown\n"
        "       --shutdown-temperature <C>, --gpu-sensors-disable\n\n"
        "All TIME values are in seconds. See README.md for the full reference.\n",
        BRS_VERSION);
}

}  // namespace brs
