// Host fake of the slice of Arduino.h that backup_manager.cpp and ArduinoJson need.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using std::min;

class String {
public:
    String() = default;
    String(const char *s) : s_(s ? s : "") {}
    String(const std::string &s) : s_(s) {}
    String(char c) : s_(1, c) {}
    explicit String(int v) : s_(std::to_string(v)) {}
    String &operator=(const char *s) {
        s_ = s ? s : "";
        return *this;
    }
    const char *c_str() const { return s_.c_str(); }
    size_t length() const { return s_.size(); }
    bool isEmpty() const { return s_.empty(); }
    bool concat(const char *s) {
        s_ += s;
        return true;
    }
    bool concat(char c) {
        s_ += c;
        return true;
    }
    bool startsWith(const String &p) const { return s_.compare(0, p.s_.size(), p.s_) == 0; }
    String substring(size_t from) const { return from >= s_.size() ? String() : String(s_.substr(from)); }
    String substring(size_t from, size_t to) const {
        if (from >= s_.size() || to <= from) return String();
        return String(s_.substr(from, to - from));
    }
    int lastIndexOf(char c) const {
        size_t p = s_.rfind(c);
        return p == std::string::npos ? -1 : (int)p;
    }
    char operator[](size_t i) const { return s_[i]; }
    String &operator+=(const String &o) {
        s_ += o.s_;
        return *this;
    }
    String &operator+=(const char *o) {
        s_ += o;
        return *this;
    }
    String &operator+=(char c) {
        s_ += c;
        return *this;
    }
    bool operator==(const String &o) const { return s_ == o.s_; }
    bool operator!=(const String &o) const { return s_ != o.s_; }
    bool operator==(const char *o) const { return s_ == o; }
    bool operator<(const String &o) const { return s_ < o.s_; }
    const std::string &str() const { return s_; }
    std::string::const_iterator begin() const { return s_.begin(); }
    std::string::const_iterator end() const { return s_.end(); }

private:
    std::string s_;
};

inline String operator+(const String &a, const String &b) { return String(a.str() + b.str()); }
inline String operator+(const String &a, const char *b) { return String(a.str() + b); }
inline String operator+(const char *a, const String &b) { return String(std::string(a) + b.str()); }

class Print {
public:
    virtual ~Print() = default;
    virtual size_t write(uint8_t c) = 0;
    virtual size_t write(const uint8_t *buf, size_t len) {
        size_t n = 0;
        while (n < len && write(buf[n])) n++;
        return n;
    }
};

class Printable {
public:
    virtual ~Printable() = default;
    virtual size_t printTo(Print &p) const = 0;
};

class Stream : public Print {
public:
    virtual int read() = 0;
    virtual size_t readBytes(char *buf, size_t len) {
        size_t n = 0;
        int c;
        while (n < len && (c = read()) >= 0) buf[n++] = (char)c;
        return n;
    }
};

#define log_w(fmt, ...) std::fprintf(stderr, "[W] " fmt "\n", ##__VA_ARGS__)
#define log_e(fmt, ...) std::fprintf(stderr, "[E] " fmt "\n", ##__VA_ARGS__)
#define log_i(fmt, ...) ((void)0)
