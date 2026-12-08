#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

uint32_t Diagnostics::addFile(std::string name) {
    files_.push_back(std::move(name));
    return static_cast<uint32_t>(files_.size() - 1);
}

const std::string& Diagnostics::fileName(uint32_t id) const {
    return files_[id < files_.size() ? id : 0];
}

void Diagnostics::report(Severity sev, SourceLoc loc, std::string msg) {
    if (sev == Severity::Error) ++errors_;
    if (sev == Severity::Warning) ++warnings_;
    list_.push_back({sev, loc, std::move(msg)});
}

std::string Diagnostics::format(const Diagnostic& d) const {
    std::string s;
    if (d.loc.valid())
        s += fileName(d.loc.file) + ":" + std::to_string(d.loc.line) + ":" + std::to_string(d.loc.col) + ": ";
    s += d.severity == Severity::Error ? "error: " : d.severity == Severity::Warning ? "warning: " : "note: ";
    s += d.message;
    return s;
}

std::string Diagnostics::formatAll() const {
    std::string s;
    for (const auto& d : list_) s += format(d) + "\n";
    return s;
}

void Diagnostics::throwIfErrors() const {
    if (!hasErrors()) return;
    std::string msg;
    for (const auto& d : list_)
        if (d.severity == Severity::Error) msg += format(d) + "\n";
    if (!msg.empty()) msg.pop_back();
    throw FrontendError(msg);
}

}  // namespace coreflow
