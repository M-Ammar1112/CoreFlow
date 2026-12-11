#include "coreflow/frontend/preprocess.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace coreflow::frontend {
namespace {

bool isIdStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool isIdChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

class Preprocessor {
  public:
    Preprocessor(Diagnostics& d, MacroTable& m, const std::vector<std::string>& dirs)
        : diag_(d), macros_(m), dirs_(dirs) {}

    std::string run(std::string_view src, const std::string& file, int depth) {
        if (depth > 16) {
            diag_.error({}, "`include nesting too deep (recursive include of '" + file + "'?)");
            throw FrontendError(diag_.format(diag_.all().back()));
        }
        std::string out;
        std::vector<Cond> conds;
        size_t pos = 0;
        const std::string s(src);
        auto active = [&] {
            for (const auto& c : conds)
                if (!c.on) return false;
            return true;
        };
        while (pos < s.size()) {
            char c = s[pos];
            if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '/') {  // line comment: copy through
                size_t e = s.find('\n', pos);
                if (e == std::string::npos) e = s.size();
                if (active()) out.append(s, pos, e - pos);
                pos = e;
                continue;
            }
            if (c == '/' && pos + 1 < s.size() && s[pos + 1] == '*') {
                size_t e = s.find("*/", pos + 2);
                e = e == std::string::npos ? s.size() : e + 2;
                for (size_t i = pos; i < e; ++i)
                    if (s[i] == '\n' || active()) out += s[i];
                pos = e;
                continue;
            }
            if (c == '"') {  // string: copy through
                size_t e = pos + 1;
                while (e < s.size() && s[e] != '"' && s[e] != '\n') e += (s[e] == '\\' ? 2 : 1);
                if (e < s.size()) ++e;
                if (active()) out.append(s, pos, e - pos);
                pos = e;
                continue;
            }
            if (c != '`') {
                if (c == '\n' || active()) out += c;
                ++pos;
                continue;
            }
            // directive or macro use
            size_t b = pos + 1, e = b;
            while (e < s.size() && isIdChar(s[e])) ++e;
            const std::string name = s.substr(b, e - b);
            if (name == "ifdef" || name == "ifndef" || name == "elsif") {
                size_t i = e;
                while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
                size_t j = i;
                while (j < s.size() && isIdChar(s[j])) ++j;
                const bool def = macros_.count(s.substr(i, j - i)) > 0;
                if (name == "elsif") {
                    if (conds.empty()) return fail("`elsif without `ifdef");
                    Cond& cd = conds.back();
                    cd.on = !cd.taken && def;
                    cd.taken = cd.taken || cd.on;
                } else {
                    const bool on = name == "ifdef" ? def : !def;
                    const bool parent = active();
                    Cond nc{on && parent, on || !parent};  // inside an inactive region nothing can turn on
                    nc.parentOn = parent;
                    conds.push_back(nc);
                }
                pos = j;
                continue;
            }
            if (name == "else") {
                if (conds.empty()) return fail("`else without `ifdef");
                Cond& cd = conds.back();
                cd.on = !cd.taken;
                cd.taken = true;
                pos = e;
                continue;
            }
            if (name == "endif") {
                if (conds.empty()) return fail("`endif without `ifdef");
                conds.pop_back();
                pos = e;
                continue;
            }
            if (!active()) {
                pos = e;
                continue;
            }
            if (name == "define") {
                pos = define(s, e, out);
                continue;
            }
            if (name == "undef") {
                size_t i = e;
                while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
                size_t j = i;
                while (j < s.size() && isIdChar(s[j])) ++j;
                macros_.erase(s.substr(i, j - i));
                pos = j;
                continue;
            }
            if (name == "include") {
                size_t q1 = s.find('"', e);
                size_t nl = s.find('\n', e);
                if (q1 == std::string::npos || (nl != std::string::npos && q1 > nl))
                    return fail("malformed `include");
                size_t q2 = s.find('"', q1 + 1);
                if (q2 == std::string::npos) return fail("malformed `include");
                out += run(readInclude(s.substr(q1 + 1, q2 - q1 - 1), file), s.substr(q1 + 1, q2 - q1 - 1),
                           depth + 1);
                pos = q2 + 1;
                continue;
            }
            if (name == "timescale" || name == "default_nettype" || name == "resetall" ||
                name == "celldefine" || name == "endcelldefine" || name == "pragma" || name == "line" ||
                name == "begin_keywords" || name == "end_keywords" || name == "unconnected_drive" ||
                name == "nounconnected_drive") {
                size_t nl = s.find('\n', e);
                pos = nl == std::string::npos ? s.size() : nl;  // directive dropped, newline kept
                continue;
            }
            auto it = macros_.find(name);
            if (it == macros_.end()) {
                diag_.error({}, "undefined macro `" + name + " in " + file);
                throw FrontendError(diag_.format(diag_.all().back()));
            }
            pos = expand(it->second, s, e, out, 0);
        }
        if (!conds.empty()) return fail("missing `endif");
        return out;
    }

  private:
    struct Cond {
        bool on, taken;
        bool parentOn = true;
    };

    std::string fail(const std::string& msg) {
        diag_.error({}, msg);
        throw FrontendError(diag_.format(diag_.all().back()));
    }

    std::string readInclude(const std::string& name, const std::string& from) {
        namespace fs = std::filesystem;
        std::vector<fs::path> cands;
        cands.push_back(fs::path(from).parent_path() / name);
        for (const auto& d : dirs_) cands.push_back(fs::path(d) / name);
        cands.push_back(fs::path(name));
        for (const auto& p : cands) {
            std::ifstream in(p, std::ios::binary);
            if (in) {
                std::stringstream ss;
                ss << in.rdbuf();
                return ss.str();
            }
        }
        fail("cannot open `include file '" + name + "'");
        return {};
    }

    size_t define(const std::string& s, size_t e, std::string& out) {
        size_t i = e;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        size_t j = i;
        while (j < s.size() && isIdChar(s[j])) ++j;
        const std::string nm = s.substr(i, j - i);
        if (nm.empty()) fail("`define needs a macro name");
        Macro m;
        if (j < s.size() && s[j] == '(') {  // function-like: parameters follow immediately
            m.functionLike = true;
            size_t k = j + 1;
            std::string cur;
            while (k < s.size() && s[k] != ')') {
                if (s[k] == ',') {
                    m.params.push_back(trim(cur));
                    cur.clear();
                } else
                    cur += s[k];
                ++k;
            }
            if (!trim(cur).empty()) m.params.push_back(trim(cur));
            j = k + 1;
        }
        std::string body;
        size_t k = j;
        while (k < s.size() && s[k] != '\n') {
            if (s[k] == '\\' && k + 1 < s.size() && s[k + 1] == '\n') {  // continuation keeps the line count
                body += ' ';
                out += '\n';
                k += 2;
                continue;
            }
            if (s[k] == '/' && k + 1 < s.size() && s[k + 1] == '/') {  // trailing comment
                while (k < s.size() && s[k] != '\n') ++k;
                break;
            }
            body += s[k++];
        }
        m.body = trim(body);
        macros_[nm] = std::move(m);
        return k;
    }

    static std::string trim(const std::string& x) {
        size_t a = x.find_first_not_of(" \t\r"), b = x.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : x.substr(a, b - a + 1);
    }

    /// Expands a macro use whose name ends at `pos`; returns the position after the use.
    size_t expand(const Macro& m, const std::string& s, size_t pos, std::string& out, int depth) {
        if (depth > 32) fail("macro expansion too deep (recursive macro?)");
        std::vector<std::string> args;
        if (m.functionLike) {
            size_t i = pos;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
            if (i >= s.size() || s[i] != '(') fail("macro needs an argument list");
            int paren = 1;
            std::string cur;
            ++i;
            while (i < s.size() && paren > 0) {
                char c = s[i];
                if (c == '(' || c == '[' || c == '{') ++paren;
                if (c == ')' || c == ']' || c == '}') --paren;
                if (paren == 0) break;
                if (c == ',' && paren == 1) {
                    args.push_back(trim(cur));
                    cur.clear();
                } else
                    cur += c;
                ++i;
            }
            args.push_back(trim(cur));
            pos = i + 1;
        }
        std::string body = m.body;
        if (m.functionLike) {  // substitute parameters
            std::string r;
            for (size_t i = 0; i < body.size();) {
                if (isIdStart(body[i])) {
                    size_t j = i;
                    while (j < body.size() && isIdChar(body[j])) ++j;
                    const std::string w = body.substr(i, j - i);
                    bool sub = false;
                    for (size_t p = 0; p < m.params.size(); ++p)
                        if (m.params[p] == w && p < args.size()) {
                            r += args[p];
                            sub = true;
                            break;
                        }
                    if (!sub) r += w;
                    i = j;
                } else
                    r += body[i++];
            }
            body = r;
        }
        // nested macro uses inside the body
        for (size_t i = 0; i < body.size();) {
            if (body[i] == '`') {
                size_t j = i + 1;
                while (j < body.size() && isIdChar(body[j])) ++j;
                auto it = macros_.find(body.substr(i + 1, j - i - 1));
                if (it == macros_.end()) fail("undefined macro `" + body.substr(i + 1, j - i - 1));
                std::string inner;
                size_t used = expand(it->second, body, j, inner, depth + 1);
                out += inner;
                i = used;
            } else
                out += body[i++];
        }
        return pos;
    }

    Diagnostics& diag_;
    MacroTable& macros_;
    const std::vector<std::string>& dirs_;
};

}  // namespace

std::string preprocess(std::string_view source, const std::string& file, Diagnostics& diag,
                       MacroTable& macros, const std::vector<std::string>& includeDirs) {
    if (source.find('`') == std::string_view::npos) return std::string(source);
    Preprocessor p(diag, macros, includeDirs);
    return p.run(source, file, 0);
}

}  // namespace coreflow::frontend
