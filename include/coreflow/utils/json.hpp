#pragma once
// Minimal JSON value, writer and parser (insertion-ordered objects => deterministic output).
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace coreflow {

class Json {
  public:
    enum class Kind : uint8_t { Null, Bool, Int, Double, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : kind_(Kind::Bool), b_(v) {}
    Json(int v) : kind_(Kind::Int), i_(v) {}
    Json(long v) : kind_(Kind::Int), i_(v) {}
    Json(long long v) : kind_(Kind::Int), i_(v) {}
    Json(unsigned v) : kind_(Kind::Int), i_(static_cast<int64_t>(v)) {}
    Json(unsigned long v) : kind_(Kind::Int), i_(static_cast<int64_t>(v)) {}
    Json(unsigned long long v) : kind_(Kind::Int), i_(static_cast<int64_t>(v)) {}
    Json(double v) : kind_(Kind::Double), d_(v) {}
    Json(const char* v) : kind_(Kind::String), s_(v) {}
    Json(std::string v) : kind_(Kind::String), s_(std::move(v)) {}
    Json(std::string_view v) : kind_(Kind::String), s_(v) {}

    static Json array() {
        Json j;
        j.kind_ = Kind::Array;
        return j;
    }
    static Json object() {
        Json j;
        j.kind_ = Kind::Object;
        return j;
    }

    [[nodiscard]] Kind kind() const { return kind_; }
    [[nodiscard]] bool isNull() const { return kind_ == Kind::Null; }
    [[nodiscard]] bool isBool() const { return kind_ == Kind::Bool; }
    [[nodiscard]] bool isInt() const { return kind_ == Kind::Int; }
    [[nodiscard]] bool isNumber() const { return kind_ == Kind::Int || kind_ == Kind::Double; }
    [[nodiscard]] bool isString() const { return kind_ == Kind::String; }
    [[nodiscard]] bool isArray() const { return kind_ == Kind::Array; }
    [[nodiscard]] bool isObject() const { return kind_ == Kind::Object; }

    [[nodiscard]] bool asBool() const;
    [[nodiscard]] int64_t asInt() const;
    [[nodiscard]] double asDouble() const;
    [[nodiscard]] const std::string& asString() const;
    [[nodiscard]] const Array& items() const { return a_; }
    [[nodiscard]] const Object& members() const { return o_; }

    /// Object access: inserts a null member when missing.
    Json& operator[](const std::string& key);
    [[nodiscard]] const Json* find(std::string_view key) const;
    [[nodiscard]] const Json& at(std::string_view key) const;  // throws CoreFlowError when missing
    void push(Json v);
    [[nodiscard]] size_t size() const { return kind_ == Kind::Array ? a_.size() : o_.size(); }

    [[nodiscard]] std::string dump(int indent = 2) const;
    static Json parse(std::string_view text);  // throws CoreFlowError on malformed input

  private:
    void dumpTo(std::string& out, int indent, int level) const;
    Kind kind_ = Kind::Null;
    bool b_ = false;
    int64_t i_ = 0;
    double d_ = 0;
    std::string s_;
    Array a_;
    Object o_;
};

std::string jsonEscape(std::string_view s);

}  // namespace coreflow
