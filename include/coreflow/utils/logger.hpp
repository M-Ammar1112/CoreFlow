#pragma once
#include <chrono>
#include <iosfwd>
#include <string>
#include <utility>
#include <vector>

namespace coreflow {

enum class LogLevel { Error = 0, Warning = 1, Info = 2, Debug = 3 };

/// Collects every message (for run-directory log files) and optionally echoes to a stream.
class Logger {
  public:
    struct Entry {
        LogLevel level;
        std::string channel;  // e.g. "synthesis", "verification"
        std::string text;
    };

    explicit Logger(std::ostream* console = nullptr, LogLevel consoleLevel = LogLevel::Info)
        : console_(console), consoleLevel_(consoleLevel) {}

    void log(LogLevel level, const std::string& channel, const std::string& text);
    void info(const std::string& text, const std::string& channel = "synthesis") {
        log(LogLevel::Info, channel, text);
    }
    void warn(const std::string& text, const std::string& channel = "synthesis") {
        log(LogLevel::Warning, channel, text);
    }
    void error(const std::string& text, const std::string& channel = "synthesis") {
        log(LogLevel::Error, channel, text);
    }
    void debug(const std::string& text, const std::string& channel = "synthesis") {
        log(LogLevel::Debug, channel, text);
    }

    [[nodiscard]] const std::vector<Entry>& entries() const { return entries_; }
    [[nodiscard]] std::string render(const std::string& channel) const;  // one line per entry
    [[nodiscard]] size_t warningCount() const { return warnings_; }
    void setConsoleLevel(LogLevel l) { consoleLevel_ = l; }

  private:
    std::ostream* console_;
    LogLevel consoleLevel_;
    std::vector<Entry> entries_;
    size_t warnings_ = 0;
};

/// Wall-clock timings of named flow stages, in order of execution.
class StageTimes {
  public:
    void add(std::string name, double seconds) { stages_.emplace_back(std::move(name), seconds); }
    [[nodiscard]] const std::vector<std::pair<std::string, double>>& stages() const { return stages_; }
    [[nodiscard]] double total() const {
        double t = 0;
        for (const auto& s : stages_) t += s.second;
        return t;
    }

  private:
    std::vector<std::pair<std::string, double>> stages_;
};

class ScopedStage {
  public:
    ScopedStage(StageTimes& times, std::string name)
        : times_(times), name_(std::move(name)), start_(std::chrono::steady_clock::now()) {}
    ~ScopedStage() {
        times_.add(std::move(name_),
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count());
    }
    ScopedStage(const ScopedStage&) = delete;
    ScopedStage& operator=(const ScopedStage&) = delete;

  private:
    StageTimes& times_;
    std::string name_;
    std::chrono::steady_clock::time_point start_;
};

/// Simple stopwatch used by algorithm time limits.
class Stopwatch {
  public:
    Stopwatch() : start_(std::chrono::steady_clock::now()) {}
    [[nodiscard]] double seconds() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
    }

  private:
    std::chrono::steady_clock::time_point start_;
};

}  // namespace coreflow
