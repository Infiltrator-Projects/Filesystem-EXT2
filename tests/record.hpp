// SPDX-License-Identifier: GPL-3.0-or-later
// Infiltrator Projects. Strict input reader for build and test records only.
// Keep object keys unique, preserve integer spelling and bound nesting and input.
#pragma once
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace records {
using std::string;
inline void require(bool ok, const string &message) {
    if (!ok) throw std::runtime_error(message);
}
struct Value {
    enum Type { Null, Boolean, Number, Text, Array, Object };
    Type type = Null;
    string scalar;
    std::vector<Value> items;
    std::map<string, Value> fields;

    const Value &at(const string &key) const {
        auto i = fields.find(key);
        require(i != fields.end(), "Missing field " + key);
        return i->second;
    }
    const std::vector<Value> &array() const {
        require(type == Array, "Expected an array");
        return items;
    }
    const string &text() const {
        require(type == Text, "Expected a string");
        return scalar;
    }
    const string &line() const {
        require(!text().empty() && scalar.find_first_of("\t\n\r") == string::npos &&
                scalar.find('\0') == string::npos, "Invalid single-line field");
        return scalar;
    }
    bool flag() const {
        require(type == Boolean, "Expected a boolean");
        return scalar == "true";
    }
    std::uint64_t count() const {
        std::uint64_t n = 0;
        auto end = scalar.data() + scalar.size();
        auto r = std::from_chars(scalar.data(), end, n);
        require(type == Number && r.ec == std::errc{} && r.ptr == end, "Invalid unsigned count");
        return n;
    }
    bool operator==(const Value &v) const {
        return type == v.type && scalar == v.scalar && items == v.items && fields == v.fields;
    }
};
class Reader {
    std::string_view in;
    size_t pos = 0, nodes = 0;
    char peek() const { return pos == in.size() ? '\0' : in[pos]; }
    char next() {
        require(pos < in.size(), "Truncated JSON");
        return in[pos++];
    }
    bool take(char c) {
        if (peek() != c) return false;
        ++pos;
        return true;
    }
    void spaces() {
        while (take(' ') || take('\n') || take('\t') || take('\r')) {}
    }
    unsigned hex4() {
        unsigned v = 0;
        for (int j = 0; j < 4; ++j) {
            const char ch = next();
            v *= 16;
            if (ch >= '0' && ch <= '9') v += ch - '0';
            else if (ch >= 'a' && ch <= 'f') v += ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') v += ch - 'A' + 10;
            else throw std::runtime_error("Invalid Unicode escape");
        }
        return v;
    }
    static void utf8(string &s, unsigned c) {
        require(c <= 0x10ffff && (c < 0xd800 || c > 0xdfff), "Invalid Unicode scalar");
        if (c < 128) { s += char(c); return; }
        if (c >= 65536) { s += char(0xf0 | (c >> 18)); s += char(0x80 | ((c >> 12) & 63)); }
        else if (c >= 2048) s += char(0xe0 | (c >> 12));
        else s += char(0xc0 | (c >> 6));
        if (c >= 2048) s += char(0x80 | ((c >> 6) & 63));
        s += char(0x80 | (c & 63));
    }
    string quoted() {
        require(take('"'), "Expected a quoted string");
        string s;
        while (!take('"')) {
            unsigned char c = next();
            require(c >= 32, "Control byte in JSON string");
            if (c >= 128) {
                require(c >= 0xc2 && c <= 0xf4, "Invalid UTF-8");
                int n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
                unsigned u = c & (0x3f >> n);
                for (int i = 0; i < n; ++i) {
                    unsigned char b = next();
                    require((b & 0xc0) == 0x80, "Invalid UTF-8 continuation");
                    u = (u << 6) | (b & 63);
                }
                require(u >= (n == 1 ? 128u : n == 2 ? 2048u : 65536u), "Overlong UTF-8");
                utf8(s,u);
            } else if (c != '\\') s += char(c);
            else {
                char e = next();
                if (e == 'u') {
                    unsigned u = hex4();
                    if (u >= 0xd800 && u <= 0xdbff) {
                        require(take('\\') && take('u'), "Missing low surrogate");
                        unsigned lo = hex4();
                        require(lo >= 0xdc00 && lo <= 0xdfff, "Invalid low surrogate");
                        u = 65536 + (u - 0xd800) * 1024 + lo - 0xdc00;
                    }
                    utf8(s,u);
                } else {
                    auto j = std::string_view("\"\\/bfnrt").find(e);
                    require(j != string::npos, "Invalid string escape");
                    s += "\"\\/\b\f\n\r\t"[j];
                }
            }
        }
        return s;
    }
    void digits() {
        auto start = pos;
        while (peek() >= '0' && peek() <= '9') ++pos;
        require(pos > start, "Invalid number");
    }
    Value read(unsigned depth) {
        require(depth <= 64 && ++nodes <= 500000, "JSON input too complex");
        spaces();
        Value v;
        if (take('{')) {
            v.type = Value::Object;
            spaces();
            if (take('}')) return v;
            do {
                spaces();
                string name = quoted();
                spaces();
                require(take(':'), "Missing field separator");
                require(v.fields.emplace(name, read(depth+1)).second, "Duplicate object key");
                spaces();
            } while (take(','));
            require(take('}'), "Invalid object");
        } else if (take('[')) {
            v.type = Value::Array;
            spaces();
            if (take(']')) return v;
            do {
                v.items.push_back(read(depth+1));
                spaces();
            } while (take(','));
            require(take(']'), "Invalid array");
        } else if (peek() == '"') {
            v.type = Value::Text;
            v.scalar = quoted();
        } else if (peek() == 't' || peek() == 'f' || peek() == 'n') {
            string word = peek() == 't' ? "true" : peek() == 'f' ? "false" : "null";
            require(in.substr(pos, word.size()) == word, "Invalid literal");
            pos += word.size();
            v.type = word == "null" ? Value::Null : Value::Boolean;
            v.scalar = word;
        } else {
            v.type = Value::Number;
            auto start = pos;
            take('-');
            if (!take('0')) digits();
            if (take('.')) digits();
            if (take('e') || take('E')) { if (!take('-')) take('+'); digits(); }
            v.scalar = in.substr(start, pos - start);
        }
        return v;
    }
public:
    explicit Reader(std::string_view s) : in(s) {}
    Value parse() {
        auto v = read(0);
        spaces();
        require(pos == in.size(), "Trailing JSON data");
        return v;
    }
};
inline Value load(const string &path = "-") {
    std::ifstream file;
    if (path != "-") file.open(path,std::ios::binary);
    std::istream &stream = path == "-" ? std::cin : file;
    string data;
    char buf[16384];
    while (stream.read(buf,sizeof buf) || stream.gcount()) {
        data.append(buf,stream.gcount());
        require(data.size() <= 32*1024*1024, "Input exceeds 32 MiB");
    }
    require(stream.eof() && !stream.bad(), "Cannot read " + path);
    return Reader(data).parse();
}
inline string quote(const string &input) {
    string s = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') s += '\\';
        if (c < 32) {
            s += "\\u00";
            s += hex[c >> 4];
            s += hex[c & 15];
        } else s += char(c);
    }
    return s + '"';
}
inline string encode(const Value &v) {
    if (v.type == Value::Text) return quote(v.scalar);
    if (v.type != Value::Array && v.type != Value::Object) return v.scalar;
    string s, sep;
    for (auto &e : v.fields) { s += sep + quote(e.first) + ":" + encode(e.second); sep = ","; }
    for (auto &e : v.items) { s += sep + encode(e); sep = ","; }
    return v.type == Value::Array ? "[" + s + "]" : "{" + s + "}";
}
} // namespace records
