// json.hpp — a small, ordered JSON value with a JSONC-tolerant parser.
//
// Objects keep their insertion order (configs and sessions stay readable when
// written back). Lookups on a missing key or a wrong type never throw: they
// return a shared null value, so `cfg["provider"]["x"]["options"].str()` is
// always safe.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oc {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Member = std::pair<std::string, Json>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool b) : type_(Type::Bool), b_(b) {}
    Json(int v) : type_(Type::Number), n_((double)v) {}
    Json(unsigned v) : type_(Type::Number), n_((double)v) {}
    Json(long v) : type_(Type::Number), n_((double)v) {}
    Json(unsigned long v) : type_(Type::Number), n_((double)v) {}
    Json(long long v) : type_(Type::Number), n_((double)v) {}
    Json(unsigned long long v) : type_(Type::Number), n_((double)v) {}
    Json(double v) : type_(Type::Number), n_(v) {}
    Json(const char* s) : type_(Type::String), s_(s ? s : "") {}
    Json(std::string s) : type_(Type::String), s_(std::move(s)) {}
    Json(std::string_view s) : type_(Type::String), s_(s) {}

    static Json array() { Json j; j.type_ = Type::Array; return j; }
    static Json object() { Json j; j.type_ = Type::Object; return j; }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    // Typed reads with defaults (never throw).
    bool boolean(bool def = false) const { return type_ == Type::Bool ? b_ : def; }
    double number(double def = 0) const { return type_ == Type::Number ? n_ : def; }
    int64_t integer(int64_t def = 0) const { return type_ == Type::Number ? (int64_t)n_ : def; }
    std::string str(const std::string& def = "") const { return type_ == Type::String ? s_ : def; }
    const std::string& string_ref() const;   // empty string when not a string

    // Object access. Non-const operator[] turns a null into an object and
    // appends a missing key, which can move the other members: a reference
    // from j["a"] dies when j["b"] adds a key. Read through a const Json&
    // (as in j["a"].str(j["b"].str())) unless you mean to write.
    Json& operator[](const std::string& key);
    Json& operator[](const char* key) { return (*this)[std::string(key)]; }
    const Json& operator[](const std::string& key) const;
    const Json& operator[](const char* key) const { return (*this)[std::string(key)]; }
    bool has(const std::string& key) const { return find(key) != nullptr; }
    const Json* find(const std::string& key) const;
    Json* find(const std::string& key);
    bool erase(const std::string& key);
    Json& set(const std::string& key, Json v) { (*this)[key] = std::move(v); return *this; }

    // Array access. push_back turns a null into an array.
    Json& operator[](size_t i);
    const Json& operator[](size_t i) const;
    Json& operator[](int i) { return (*this)[(size_t)i]; }
    const Json& operator[](int i) const { return (*this)[(size_t)i]; }
    void push_back(Json v);
    size_t size() const;
    bool empty() const { return size() == 0; }

    std::vector<Member>& items() { return o_; }
    const std::vector<Member>& items() const { return o_; }
    std::vector<Json>& elements() { return a_; }
    const std::vector<Json>& elements() const { return a_; }

    // Serialisation. indent < 0: compact.
    std::string dump(int indent = -1) const;
    // Compact, in a string of exactly its size: a model request of a few MB
    // takes its size once, not up to twice while the string grows.
    std::string dump_sized() const;
    size_t dump_size() const;   // the compact dump's length in bytes

    // Parsing. jsonc = allow // and /* */ comments and trailing commas.
    static bool parse(std::string_view text, Json& out, std::string* err = nullptr, bool jsonc = true);
    static Json parse_or(std::string_view text);
    static Json parse_or(std::string_view text, Json def);

    // Deep merge: objects merge by key (recursively); anything else replaces.
    void merge(const Json& other);

    bool operator==(const Json& o) const;
    bool operator!=(const Json& o) const { return !(*this == o); }

    static const Json& null_ref();

private:
    void dump_to(std::string& out, int indent, int level) const;

    Type type_ = Type::Null;
    bool b_ = false;
    double n_ = 0;
    std::string s_;
    std::vector<Json> a_;
    std::vector<Member> o_;
};

// Escapes a string as a JSON string literal (with quotes).
std::string json_quote(std::string_view s);

}  // namespace oc
