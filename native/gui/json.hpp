// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 CoAsia Nexell Co., Ltd.
#pragma once
// json.hpp - just enough JSON to read what `python3 -m swisp_tune state|results`
// prints. Missing keys and wrong types read as empty/0, never throw: the GUI
// shows what is there.

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gui {

class Json {
public:
    enum Type { Null, Bool, Num, Str, Arr, Obj };

    static Json parse(const std::string& s, std::string* err = nullptr) {
        size_t i = 0;
        Json v;
        if (!parseValue(s, i, v)) {
            if (err) *err = "JSON parse error at " + std::to_string(i);
            return Json();
        }
        return v;
    }

    Type type() const { return t_; }
    bool isNull() const { return t_ == Null; }
    bool isObj() const { return t_ == Obj; }
    bool isArr() const { return t_ == Arr; }
    bool has(const std::string& k) const { return t_ == Obj && o_->count(k) > 0; }

    const Json& operator[](const std::string& k) const {
        if (t_ != Obj) return none();
        auto it = o_->find(k);
        return it == o_->end() ? none() : it->second;
    }
    const Json& operator[](size_t i) const { return t_ == Arr && i < a_->size() ? (*a_)[i] : none(); }
    size_t size() const { return t_ == Arr ? a_->size() : t_ == Obj ? o_->size() : 0; }
    const std::vector<Json>& items() const { static const std::vector<Json> e; return t_ == Arr ? *a_ : e; }
    const std::map<std::string, Json>& fields() const {
        static const std::map<std::string, Json> e;
        return t_ == Obj ? *o_ : e;
    }

    std::string str(const std::string& d = "") const {
        if (t_ == Str) return s_;
        if (t_ == Num) {
            char b[32];
            if (n_ == (long long)n_) std::snprintf(b, sizeof b, "%lld", (long long)n_);
            else std::snprintf(b, sizeof b, "%g", n_);
            return b;
        }
        if (t_ == Bool) return b_ ? "true" : "false";
        return d;
    }
    double num(double d = 0) const { return t_ == Num ? n_ : t_ == Bool ? (b_ ? 1 : 0) : d; }
    int i(int d = 0) const { return t_ == Num ? (int)n_ : d; }
    bool b(bool d = false) const { return t_ == Bool ? b_ : t_ == Num ? n_ != 0 : d; }

private:
    static const Json& none() { static const Json n; return n; }

    static void ws(const std::string& s, size_t& i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) ++i;
    }
    static void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
        } else {
            o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
            o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
        }
    }
    static bool parseString(const std::string& s, size_t& i, std::string& o) {
        if (s[i] != '"') return false;
        ++i;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                const char c = s[++i];
                switch (c) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'u': {
                    if (i + 4 >= s.size()) return false;
                    unsigned cp = std::strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16);
                    i += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u') {
                        const unsigned lo = std::strtoul(s.substr(i + 3, 4).c_str(), nullptr, 16);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                    utf8(o, cp);
                    break;
                }
                default: o += c;
                }
                ++i;
            } else {
                o += s[i++];
            }
        }
        if (i >= s.size()) return false;
        ++i;
        return true;
    }
    static bool parseValue(const std::string& s, size_t& i, Json& v) {
        ws(s, i);
        if (i >= s.size()) return false;
        const char c = s[i];
        if (c == '{') {
            v.t_ = Obj;
            v.o_ = std::make_shared<std::map<std::string, Json>>();
            ++i;
            ws(s, i);
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (i < s.size()) {
                ws(s, i);
                std::string k;
                if (!parseString(s, i, k)) return false;
                ws(s, i);
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                Json x;
                if (!parseValue(s, i, x)) return false;
                (*v.o_)[k] = x;
                ws(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return false;
            }
            return false;
        }
        if (c == '[') {
            v.t_ = Arr;
            v.a_ = std::make_shared<std::vector<Json>>();
            ++i;
            ws(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size()) {
                Json x;
                if (!parseValue(s, i, x)) return false;
                v.a_->push_back(x);
                ws(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
            return false;
        }
        if (c == '"') { v.t_ = Str; return parseString(s, i, v.s_); }
        if (s.compare(i, 4, "true") == 0) { v.t_ = Bool; v.b_ = true; i += 4; return true; }
        if (s.compare(i, 5, "false") == 0) { v.t_ = Bool; v.b_ = false; i += 5; return true; }
        if (s.compare(i, 4, "null") == 0) { v.t_ = Null; i += 4; return true; }
        if (s.compare(i, 3, "NaN") == 0) { v.t_ = Null; i += 3; return true; }
        if (s.compare(i, 8, "Infinity") == 0) { v.t_ = Null; i += 8; return true; }
        if (s.compare(i, 9, "-Infinity") == 0) { v.t_ = Null; i += 9; return true; }
        char* end = nullptr;
        const double d = std::strtod(s.c_str() + i, &end);
        if (end == s.c_str() + i) return false;
        i = end - s.c_str();
        v.t_ = Num;
        v.n_ = d;
        return true;
    }

    Type t_ = Null;
    bool b_ = false;
    double n_ = 0;
    std::string s_;
    std::shared_ptr<std::vector<Json>> a_;
    std::shared_ptr<std::map<std::string, Json>> o_;
};

} // namespace gui
