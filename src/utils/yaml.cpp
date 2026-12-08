#include "coreflow/utils/yaml.hpp"

#include <cstdlib>

#include "coreflow/utils/diagnostics.hpp"
#include "coreflow/utils/text.hpp"

namespace coreflow {
namespace {

struct Line {
    int indent;
    std::string text;  // comment-stripped, trimmed
    int number;
};

[[noreturn]] void fail(int line, const std::string& msg) {
    throw CoreFlowError("YAML line " + std::to_string(line) + ": " + msg);
}

std::string stripComment(const std::string& s) {
    bool inS = false, inD = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\'' && !inD)
            inS = !inS;
        else if (s[i] == '"' && !inS)
            inD = !inD;
        else if (s[i] == '#' && !inS && !inD && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t'))
            return s.substr(0, i);
    }
    return s;
}

Json scalar(std::string_view raw, int line) {
    std::string_view t = trim(raw);
    if (t.empty() || t == "~" || t == "null") return Json();
    if (t.front() == '"' || t.front() == '\'') {
        if (t.size() < 2 || t.back() != t.front()) fail(line, "unterminated quoted string");
        return Json(std::string(t.substr(1, t.size() - 2)));
    }
    if (t.front() == '[' || t.front() == '{')
        fail(line, "flow collections ([...] / {...}) are not supported; use block style");
    if (t == "true" || t == "True" || t == "yes") return Json(true);
    if (t == "false" || t == "False" || t == "no") return Json(false);
    std::string s(t);
    char* end = nullptr;
    long long iv = std::strtoll(s.c_str(), &end, 10);
    if (end && *end == '\0') return Json(iv);
    double dv = std::strtod(s.c_str(), &end);
    if (end && *end == '\0') return Json(dv);
    return Json(s);
}

class YamlParser {
  public:
    explicit YamlParser(std::vector<Line> lines) : lines_(std::move(lines)) {}
    Json parse() {
        if (lines_.empty()) return Json::object();
        Json v = parseBlock(lines_[0].indent);
        if (pos_ < lines_.size()) fail(lines_[pos_].number, "unexpected indentation");
        return v;
    }

  private:
    Json parseBlock(int indent) {
        if (lines_[pos_].text.rfind("- ", 0) == 0 || lines_[pos_].text == "-") return parseSeq(indent);
        return parseMap(indent);
    }
    Json parseSeq(int indent) {
        Json arr = Json::array();
        while (pos_ < lines_.size() && lines_[pos_].indent == indent &&
               (lines_[pos_].text.rfind("- ", 0) == 0 || lines_[pos_].text == "-")) {
            const Line& l = lines_[pos_];
            std::string rest = l.text == "-" ? "" : std::string(trim(l.text.substr(2)));
            if (rest.empty()) {
                ++pos_;
                if (pos_ < lines_.size() && lines_[pos_].indent > indent)
                    arr.push(parseBlock(lines_[pos_].indent));
                else
                    arr.push(Json());
            } else if (rest.find(": ") != std::string::npos || rest.back() == ':') {
                fail(l.number, "mappings inside sequence items are not supported by this YAML subset");
            } else {
                arr.push(scalar(rest, l.number));
                ++pos_;
            }
        }
        return arr;
    }
    Json parseMap(int indent) {
        Json obj = Json::object();
        while (pos_ < lines_.size()) {
            const Line& l = lines_[pos_];
            if (l.indent < indent) break;
            if (l.indent > indent) fail(l.number, "unexpected indentation");
            if (l.text.rfind("- ", 0) == 0)
                fail(l.number, "sequence item where a 'key: value' mapping entry was expected");
            size_t colon = findColon(l.text);
            if (colon == std::string::npos) fail(l.number, "expected 'key: value'");
            std::string key(trim(l.text.substr(0, colon)));
            if (key.empty()) fail(l.number, "empty key");
            if (obj.find(key)) fail(l.number, "duplicate key '" + key + "'");
            std::string rest(trim(l.text.substr(colon + 1)));
            int lineNo = l.number;
            ++pos_;
            if (!rest.empty())
                obj[key] = scalar(rest, lineNo);
            else if (pos_ < lines_.size() && lines_[pos_].indent > indent)
                obj[key] = parseBlock(lines_[pos_].indent);
            else if (pos_ < lines_.size() && lines_[pos_].indent == indent &&
                     lines_[pos_].text.rfind("- ", 0) == 0)
                obj[key] = parseSeq(indent);
            else
                obj[key] = Json();
        }
        return obj;
    }
    static size_t findColon(const std::string& s) {
        bool inS = false, inD = false;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\'' && !inD)
                inS = !inS;
            else if (s[i] == '"' && !inS)
                inD = !inD;
            else if (s[i] == ':' && !inS && !inD && (i + 1 == s.size() || s[i + 1] == ' '))
                return i;
        }
        return std::string::npos;
    }
    std::vector<Line> lines_;
    size_t pos_ = 0;
};

void emit(const Json& v, int level, std::string& out);

std::string scalarText(const Json& v) {
    switch (v.kind()) {
        case Json::Kind::Null:
            return "null";
        case Json::Kind::Bool:
            return v.asBool() ? "true" : "false";
        case Json::Kind::Int:
            return std::to_string(v.asInt());
        case Json::Kind::Double:
            return v.dump();
        default: {
            const std::string& s = v.asString();
            bool plain = !s.empty();
            for (char c : s)
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '/' ||
                      c == '-'))
                    plain = false;
            if (plain && (scalar(s, 0).isString())) return s;
            return "\"" + s + "\"";
        }
    }
}

void emit(const Json& v, int level, std::string& out) {
    std::string pad(static_cast<size_t>(level) * 2, ' ');
    if (v.isObject()) {
        for (const auto& [k, val] : v.members()) {
            if (val.isObject() || val.isArray()) {
                out += pad + k + ":\n";
                emit(val, level + 1, out);
            } else
                out += pad + k + ": " + scalarText(val) + "\n";
        }
    } else if (v.isArray()) {
        for (const auto& item : v.items()) out += pad + "- " + scalarText(item) + "\n";
    }
}

}  // namespace

Json parseYaml(std::string_view text) {
    std::vector<Line> lines;
    int no = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        std::string raw(text.substr(start, end - start));
        ++no;
        std::string body = stripComment(raw);
        while (!body.empty() && (body.back() == ' ' || body.back() == '\r' || body.back() == '\t'))
            body.pop_back();
        size_t ind = 0;
        while (ind < body.size() && body[ind] == ' ') ++ind;
        if (ind < body.size() && body[ind] == '\t') fail(no, "tabs are not allowed for indentation");
        if (ind < body.size() && body != "---")
            lines.push_back({static_cast<int>(ind), body.substr(ind), no});
        start = end + 1;
    }
    return YamlParser(std::move(lines)).parse();
}

std::string toYaml(const Json& value) {
    std::string out;
    emit(value, 0, out);
    return out;
}

}  // namespace coreflow
