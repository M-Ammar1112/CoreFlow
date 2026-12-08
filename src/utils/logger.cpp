#include "coreflow/utils/logger.hpp"

#include <ostream>

namespace coreflow {

static const char* levelName(LogLevel l) {
    switch (l) {
        case LogLevel::Error:
            return "ERROR";
        case LogLevel::Warning:
            return "WARN ";
        case LogLevel::Info:
            return "INFO ";
        case LogLevel::Debug:
            return "DEBUG";
    }
    return "?";
}

void Logger::log(LogLevel level, const std::string& channel, const std::string& text) {
    if (level == LogLevel::Warning) ++warnings_;
    entries_.push_back({level, channel, text});
    if (console_ && static_cast<int>(level) <= static_cast<int>(consoleLevel_)) {
        std::ostream& os = *console_;
        if (level == LogLevel::Info)
            os << "[coreflow] " << text << '\n';
        else
            os << "[coreflow] "
               << (level == LogLevel::Error     ? "error: "
                   : level == LogLevel::Warning ? "warning: "
                                                : "debug: ")
               << text << '\n';
    }
}

std::string Logger::render(const std::string& channel) const {
    std::string s;
    for (const auto& e : entries_)
        if (channel.empty() || e.channel == channel)
            s += std::string("[") + levelName(e.level) + "] " + e.text + "\n";
    return s;
}

}  // namespace coreflow
