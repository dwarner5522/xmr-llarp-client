#include "HugePages.h"

#include <randomx.h>
#include <unistd.h>

#include <fstream>
#include <string>

#include "Log.h"
#include "Platform.h"

namespace brs::hugepages {

namespace {

constexpr unsigned long long kMB = 1ULL << 20, kGB = 1ULL << 30;
constexpr unsigned long long kCacheBytes = 256 * kMB;      // RandomX cache (Argon2 memory)
constexpr unsigned long long kScratchpadBytes = 2 * kMB;   // one per VM

struct Pool {
    const char* dir;  // /sys/kernel/mm/hugepages/<dir>
    unsigned long long pageBytes;
    long original = -1;  // pool size before reserve(); -1 = untouched
};

Pool g_pools[2] = {{"hugepages-2048kB", 2 * kMB}, {"hugepages-1048576kB", kGB}};

long readValue(const Pool& p, const char* file) {
    std::ifstream in(std::string("/sys/kernel/mm/hugepages/") + p.dir + "/" + file);
    long v = -1;
    if (!(in >> v)) return -1;
    return v;
}

bool writeTotal(const Pool& p, long pages) {
    std::ofstream out(std::string("/sys/kernel/mm/hugepages/") + p.dir + "/nr_hugepages");
    out << pages;
    out.flush();
    return bool(out);
}

void writeProc(const char* path, const char* value) {
    std::ofstream out(path);
    out << value;
}

unsigned long long pagesFor(unsigned long long bytes, unsigned long long pageBytes) {
    return (bytes + pageBytes - 1) / pageBytes;
}

// Grows `p` so at least `need` pages are free. Returns false if they could not all be reserved.
bool ensureFree(Pool& p, unsigned long long need) {
    const long total = readValue(p, "nr_hugepages"), free = readValue(p, "free_hugepages");
    if (total < 0 || free < 0) {
        log::warn("hugepages", std::string("No ") + p.dir + " pool on this system");
        return false;
    }
    if (static_cast<unsigned long long>(free) >= need) return true;
    const long want = total + long(need - static_cast<unsigned long long>(free));
    if (!platform::isRoot()) {
        log::warn("hugepages", "Only " + std::to_string(free) + " of " + std::to_string(need) + " " +
                                   std::to_string(p.pageBytes / kMB) + " MB huge pages are free and reserving more "
                                   "needs root; run as root or: sudo sysctl -w vm.nr_hugepages=" + std::to_string(want));
        return false;
    }
    if (p.original < 0) p.original = total;
    writeTotal(p, want);
    // The kernel may reserve fewer pages than asked when memory is fragmented.
    long got = readValue(p, "nr_hugepages");
    if (got < want) {
        // Typical after long uptimes: the page cache holds most free memory in
        // small pieces. Drop it, defragment, and ask again.
        log::info("hugepages", "Only " + std::to_string(got) + " of " + std::to_string(want) +
                                   " reserved; freeing the file cache and defragmenting memory");
        sync();
        writeProc("/proc/sys/vm/drop_caches", "3");
        writeProc("/proc/sys/vm/compact_memory", "1");
        writeTotal(p, want);
        got = readValue(p, "nr_hugepages");
    }
    const std::string line = "Reserved " + std::to_string(p.pageBytes / kMB) + " MB huge pages: " +
                             std::to_string(total) + " -> " + std::to_string(got);
    if (got >= want) {
        log::info("hugepages", line);
        return true;
    }
    log::warn("hugepages", line + " (wanted " + std::to_string(want) + "; memory is too fragmented. Reserve them "
                                  "at boot: echo 'vm.nr_hugepages=" + std::to_string(want) +
                                  "' | sudo tee /etc/sysctl.d/90-hugepages.conf)");
    return false;
}

}  // namespace

bool reserve(int threads, bool use1Gb) {
    const unsigned long long datasetBytes = randomx_dataset_item_count() * RANDOMX_DATASET_ITEM_SIZE;
    Pool& small = g_pools[0];
    unsigned long long smallNeed = pagesFor(kCacheBytes, small.pageBytes) + unsigned(threads) *
                                   pagesFor(kScratchpadBytes, small.pageBytes);
    bool ok = true;
    if (use1Gb) {
        ok = ensureFree(g_pools[1], pagesFor(datasetBytes, kGB));
        if (!ok) smallNeed += pagesFor(datasetBytes, small.pageBytes);  // RandomX falls back to 2 MB pages
    } else {
        smallNeed += pagesFor(datasetBytes, small.pageBytes);
    }
    return ensureFree(small, smallNeed) && ok;
}

void restore() {
    for (Pool& p : g_pools) {
        if (p.original < 0) continue;
        // Pages still mapped become surplus and return to the system when they are freed.
        if (writeTotal(p, p.original))
            log::info("hugepages", "Restored " + std::to_string(p.pageBytes / kMB) + " MB huge pages to " +
                                       std::to_string(p.original));
        else
            log::warn("hugepages", "Could not restore the " + std::string(p.dir) + " pool to " +
                                       std::to_string(p.original));
        p.original = -1;
    }
}

}  // namespace brs::hugepages
