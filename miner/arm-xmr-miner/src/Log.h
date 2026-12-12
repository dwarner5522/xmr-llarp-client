#pragma once

#include <string>

namespace axm::log {

enum class Level { Debug, Info, Notice, Warn, Error };

// mode: 0 truncate, 1 append, 2 new timestamped file per start.
bool openFile(const std::string& path, int mode);
void setExtended(bool on);
void setConsole(bool on);
bool extended();

void write(Level level, const std::string& tag, const std::string& msg);

inline void debug(const std::string& tag, const std::string& m) { write(Level::Debug, tag, m); }
inline void info(const std::string& tag, const std::string& m) { write(Level::Info, tag, m); }
inline void notice(const std::string& tag, const std::string& m) { write(Level::Notice, tag, m); }
inline void warn(const std::string& tag, const std::string& m) { write(Level::Warn, tag, m); }
inline void error(const std::string& tag, const std::string& m) { write(Level::Error, tag, m); }

}  // namespace axm::log
