#include "Log.h"

#include <unistd.h>

#include <cstdio>
#include <ctime>
#include <mutex>

namespace axm::log {

namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
bool g_extended = false;
bool g_console = true;
bool g_color = isatty(STDOUT_FILENO);

std::string timestamp(bool forFilename) {
    char buf[64];
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, sizeof(buf), forFilename ? "%Y%m%d-%H%M%S" : "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}
}  // namespace

bool openFile(const std::string& path, int mode) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string p = path;
    if (mode == 2) {
        size_t dot = p.find_last_of('.');
        size_t slash = p.find_last_of('/');
        std::string stamp = "-" + timestamp(true);
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
            p.insert(dot, stamp);
        else
            p += stamp;
    }
    g_file = std::fopen(p.c_str(), mode == 1 ? "a" : "w");
    return g_file != nullptr;
}

void setExtended(bool on) { g_extended = on; }
void setConsole(bool on) { g_console = on; }
bool extended() { return g_extended; }

void write(Level level, const std::string& tag, const std::string& msg) {
    if (level == Level::Debug && !g_extended) return;
    static const char* names[] = {"debug", "info", "notice", "warn", "error"};
    static const char* colors[] = {"\033[90m", "", "\033[1;32m", "\033[1;33m", "\033[1;31m"};
    int li = static_cast<int>(level);
    std::string ts = timestamp(false);

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_console) {
        if (g_color)
            std::fprintf(stdout, "\033[90m[%s]\033[0m \033[36m%-7s\033[0m %s%s\033[0m\n", ts.c_str(),
                         tag.c_str(), colors[li], msg.c_str());
        else
            std::fprintf(stdout, "[%s] %-7s %s\n", ts.c_str(), tag.c_str(), msg.c_str());
        std::fflush(stdout);
    }
    if (g_file) {
        std::fprintf(g_file, "[%s] [%s] %-7s %s\n", ts.c_str(), names[li], tag.c_str(), msg.c_str());
        std::fflush(g_file);
    }
}

}  // namespace axm::log
