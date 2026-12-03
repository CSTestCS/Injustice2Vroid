// Minimal JSON DOM: parse, query and pretty-print. Enough for glTF/VRM headers
// and the mod's own config/profile files. Object key order is preserved.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace i2v {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool b) : type_(Type::Bool), bool_(b) {}
    Json(double d) : type_(Type::Number), num_(d) {}
    Json(int i) : type_(Type::Number), num_(i) {}
    Json(int64_t i) : type_(Type::Number), num_(double(i)) {}
    Json(size_t i) : type_(Type::Number), num_(double(i)) {}
    Json(float f) : type_(Type::Number), num_(f) {}
    Json(const char* s) : type_(Type::String), str_(s) {}
    Json(std::string s) : type_(Type::String), str_(std::move(s)) {}

    static Json array() { Json j; j.type_ = Type::Array; return j; }
    static Json object() { Json j; j.type_ = Type::Object; return j; }

    // Throws std::runtime_error with position info on malformed input.
    static Json parse(const std::string& text);
    std::string dump(int indent = 2) const;

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    double num(double def = 0) const { return type_ == Type::Number ? num_ : def; }
    float f(float def = 0) const { return type_ == Type::Number ? float(num_) : def; }
    int i(int def = 0) const { return type_ == Type::Number ? int(num_) : def; }
    bool b(bool def = false) const { return type_ == Type::Bool ? bool_ : def; }
    const std::string& str() const { static const std::string e; return type_ == Type::String ? str_ : e; }
    std::string str(const std::string& def) const { return type_ == Type::String ? str_ : def; }

    // Array access
    size_t size() const { return type_ == Type::Array ? arr_.size() : (type_ == Type::Object ? obj_.size() : 0); }
    const Json& operator[](size_t idx) const { return idx < arr_.size() && type_ == Type::Array ? arr_[idx] : null(); }
    const std::vector<Json>& items() const { return arr_; }
    void push(Json v) { if (type_ != Type::Array) { *this = array(); } arr_.push_back(std::move(v)); }

    // Object access (const lookup returns a shared null for missing keys)
    bool has(const std::string& key) const;
    const Json& operator[](const std::string& key) const;
    const Json& operator[](const char* key) const { return (*this)[std::string(key)]; }
    Json& set(const std::string& key, Json v);  // insert or replace, returns stored value
    Json& at(const std::string& key);           // get-or-create (object)
    void erase(const std::string& key);
    const std::vector<std::pair<std::string, Json>>& members() const { return obj_; }

    static const Json& null() { static const Json n; return n; }

private:
    void dumpTo(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool bool_ = false;
    double num_ = 0;
    std::string str_;
    std::vector<Json> arr_;
    std::vector<std::pair<std::string, Json>> obj_;
};

// Convenience helpers for float arrays like colours.
bool jsonFloats(const Json& j, float* out, size_t n);
Json jsonFromFloats(const float* v, size_t n);

}  // namespace i2v
