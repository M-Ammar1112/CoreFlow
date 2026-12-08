#include "coreflow/utils/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

bool Json::asBool() const {
    if (kind_ != Kind::Bool) throw CoreFlowError("JSON value is not a boolean");
    return b_;
}
int64_t Json::asInt() const {
    if (kind_ == Kind::Int) return i_;
    if (kind_ == Kind::Double && d_ == std::floor(d_)) return static_cast<int64_t>(d_);
    throw CoreFlowError("JSON value is not an integer");
}
double Json::asDouble() const {
    if (kind_ == Kind::Double) return d_;
    if (kind_ == Kind::Int) return static_cast<double>(i_);
    throw CoreFlowError("JSON value is not a number");
}
const std::string& Json::asString() const {
    if (kind_ != Kind::String) throw CoreFlowError("JSON value is not a string");
    return s_;
}

Json& Json::operator[](const std::string& key) {
    if (kind_ == Kind::Null) kind_ = Kind::Object;
    if (kind_ != Kind::Object) throw CoreFlowError("JSON value is not an object");
    for (auto& [k, v] : o_)
        if (k == key) return v;
    o_.emplace_back(key, Json());
    return o_.back().second;
}
const Json* Json::find(std::string_view key) const {
    if (kind_ != Kind::Object) return nullptr;
    for (const auto& [k, v] : o_)
        if (k == key) return &v;
    return nullptr;
}
const Json& Json::at(std::string_view key) const {
    if (const Json* j = find(key)) return *j;
    throw CoreFlowError("missing JSON key '" + std::string(key) + "'");
}
void Json::push(Json v) {
    if (kind_ == Kind::Null) kind_ = Kind::Array;
    if (kind_ != Kind::Array) throw CoreFlowError("JSON value is not an array");
    a_.push_back(std::move(v));
}

std::string jsonEscape(std::string_view s) {
    std::string o;
    for (char ch : s) {
        auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':
                o += "\\\"";
                break;
            case '\\':
                o += "\\\\";
                break;
            case '\n':
                o += "\\n";
                break;
            case '\t':
                o += "\\t";
                break;
            case '\r':
                o += "\\r";
                break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    o += buf;
                } else
                    o += ch;
        }
    }
    return o;
}

void Json::dumpTo(std::string& out, int indent, int level) const {
    auto nl = [&](int lv) {
        if (indent > 0) {
            out += '\n';
            out.append(static_cast<size_t>(indent * lv), ' ');
        }
    };
    switch (kind_) {
        case Kind::Null:
            out += "null";
            break;
        case Kind::Bool:
            out += b_ ? "true" : "false";
            break;
        case Kind::Int:
            out += std::to_string(i_);
            break;
        case Kind::Double: {
            if (!std::isfinite(d_)) {
                out += "null";
                break;
            }
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.6g", d_);
            out += buf;
            break;
        }
        case Kind::String:
            out += '"';
            out += jsonEscape(s_);
            out += '"';
            break;
        case Kind::Array:
            if (a_.empty()) {
                out += "[]";
                break;
            }
            out += '[';
            for (size_t i = 0; i < a_.size(); ++i) {
                if (i) out += ',';
                nl(level + 1);
                a_[i].dumpTo(out, indent, level + 1);
            }
            nl(level);
            out += ']';
            break;
        case Kind::Object:
            if (o_.empty()) {
                out += "{}";
                break;
            }
            out += '{';
            for (size_t i = 0; i < o_.size(); ++i) {
                if (i) out += ',';
                nl(level + 1);
                out += '"';
                out += jsonEscape(o_[i].first);
                out += indent > 0 ? "\": " : "\":";
                o_[i].second.dumpTo(out, indent, level + 1);
            }
            nl(level);
            out += '}';
            break;
    }
}

std::string Json::dump(int indent) const {
    std::string s;
    dumpTo(s, indent, 0);
    return s;
}

namespace {
class JsonParser {
  public:
    explicit JsonParser(std::string_view t) : t_(t) {}
    Json parseDocument() {
        Json v = parseValue();
        skipWs();
        if (pos_ != t_.size()) fail("trailing characters after JSON value");
        return v;
    }

  private:
    [[noreturn]] void fail(const std::string& m) const {
        size_t line = 1, col = 1;
        for (size_t i = 0; i < pos_ && i < t_.size(); ++i) {
            if (t_[i] == '\n') {
                ++line;
                col = 1;
            } else
                ++col;
        }
        throw CoreFlowError("JSON parse error at " + std::to_string(line) + ":" + std::to_string(col) + ": " +
                            m);
    }
    void skipWs() {
        while (pos_ < t_.size() &&
               (t_[pos_] == ' ' || t_[pos_] == '\n' || t_[pos_] == '\t' || t_[pos_] == '\r'))
            ++pos_;
    }
    bool consume(char c) {
        skipWs();
        if (pos_ < t_.size() && t_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }
    Json parseValue() {
        skipWs();
        if (pos_ >= t_.size()) fail("unexpected end of input");
        char c = t_[pos_];
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') return Json(parseString());
        if (t_.substr(pos_, 4) == "true") {
            pos_ += 4;
            return Json(true);
        }
        if (t_.substr(pos_, 5) == "false") {
            pos_ += 5;
            return Json(false);
        }
        if (t_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return Json();
        }
        return parseNumber();
    }
    Json parseObject() {
        ++pos_;
        Json o = Json::object();
        if (consume('}')) return o;
        for (;;) {
            skipWs();
            if (pos_ >= t_.size() || t_[pos_] != '"') fail("expected string key");
            std::string key = parseString();
            if (!consume(':')) fail("expected ':'");
            o[key] = parseValue();
            if (consume(',')) continue;
            if (consume('}')) return o;
            fail("expected ',' or '}'");
        }
    }
    Json parseArray() {
        ++pos_;
        Json a = Json::array();
        if (consume(']')) return a;
        for (;;) {
            a.push(parseValue());
            if (consume(',')) continue;
            if (consume(']')) return a;
            fail("expected ',' or ']'");
        }
    }
    std::string parseString() {
        ++pos_;
        std::string s;
        while (pos_ < t_.size() && t_[pos_] != '"') {
            char c = t_[pos_++];
            if (c != '\\') {
                s += c;
                continue;
            }
            if (pos_ >= t_.size()) fail("bad escape");
            char e = t_[pos_++];
            switch (e) {
                case 'n':
                    s += '\n';
                    break;
                case 't':
                    s += '\t';
                    break;
                case 'r':
                    s += '\r';
                    break;
                case 'b':
                    s += '\b';
                    break;
                case 'f':
                    s += '\f';
                    break;
                case '/':
                case '\\':
                case '"':
                    s += e;
                    break;
                case 'u': {
                    if (pos_ + 4 > t_.size()) fail("bad \\u escape");
                    unsigned cp = static_cast<unsigned>(
                        std::strtoul(std::string(t_.substr(pos_, 4)).c_str(), nullptr, 16));
                    pos_ += 4;
                    if (cp < 0x80)
                        s += static_cast<char>(cp);
                    else if (cp < 0x800) {
                        s += static_cast<char>(0xC0 | (cp >> 6));
                        s += static_cast<char>(0x80 | (cp & 0x3F));
                    } else {
                        s += static_cast<char>(0xE0 | (cp >> 12));
                        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        s += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default:
                    fail("bad escape");
            }
        }
        if (pos_ >= t_.size()) fail("unterminated string");
        ++pos_;
        return s;
    }
    Json parseNumber() {
        size_t start = pos_;
        bool isFloat = false;
        if (pos_ < t_.size() && (t_[pos_] == '-' || t_[pos_] == '+')) ++pos_;
        while (pos_ < t_.size()) {
            char c = t_[pos_];
            if (c >= '0' && c <= '9')
                ++pos_;
            else if (c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') {
                isFloat = true;
                ++pos_;
            } else
                break;
        }
        if (start == pos_) fail("unexpected character");
        std::string tok(t_.substr(start, pos_ - start));
        if (isFloat) return Json(std::strtod(tok.c_str(), nullptr));
        return Json(static_cast<long long>(std::strtoll(tok.c_str(), nullptr, 10)));
    }
    std::string_view t_;
    size_t pos_ = 0;
};
}  // namespace

Json Json::parse(std::string_view text) {
    return JsonParser(text).parseDocument();
}

}  // namespace coreflow
