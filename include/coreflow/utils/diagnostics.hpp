#pragma once
// Source-location-aware diagnostics shared by the frontend and the flow.
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace coreflow {

struct SourceLoc {
    uint32_t file = 0;
    uint32_t line = 0;  // 1-based, 0 = unknown
    uint32_t col = 0;   // 1-based
    [[nodiscard]] bool valid() const { return line != 0; }
};

enum class Severity : uint8_t { Note, Warning, Error };

struct Diagnostic {
    Severity severity = Severity::Error;
    SourceLoc loc;
    std::string message;
};

/// Thrown for unrecoverable user-facing failures whose details are already in a Diagnostics object.
class FrontendError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

/// Thrown for configuration / I/O / usage problems.
class CoreFlowError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class Diagnostics {
  public:
    uint32_t addFile(std::string name);
    [[nodiscard]] const std::string& fileName(uint32_t id) const;

    void report(Severity sev, SourceLoc loc, std::string msg);
    void error(SourceLoc loc, std::string msg) { report(Severity::Error, loc, std::move(msg)); }
    void warning(SourceLoc loc, std::string msg) { report(Severity::Warning, loc, std::move(msg)); }
    void note(SourceLoc loc, std::string msg) { report(Severity::Note, loc, std::move(msg)); }

    [[nodiscard]] bool hasErrors() const { return errors_ != 0; }
    [[nodiscard]] size_t errorCount() const { return errors_; }
    [[nodiscard]] size_t warningCount() const { return warnings_; }
    [[nodiscard]] const std::vector<Diagnostic>& all() const { return list_; }

    [[nodiscard]] std::string format(const Diagnostic& d) const;
    [[nodiscard]] std::string formatAll() const;
    /// Throws FrontendError (with the formatted diagnostics as message) when errors were reported.
    void throwIfErrors() const;

  private:
    std::vector<std::string> files_{"<unknown>"};
    std::vector<Diagnostic> list_;
    size_t errors_ = 0, warnings_ = 0;
};

}  // namespace coreflow
