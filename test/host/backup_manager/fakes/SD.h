// Host fake SD card: an in-memory FAT-like filesystem with power-loss injection.
// Every mutating step (truncating open, each written byte, rename, remove, mkdir) spends
// one unit of g_stepBudget; when it reaches zero the "power" fails (PowerLoss is thrown).
// Four error injections model SD errors that are not power cuts: g_renameFails makes a
// rename return false and change nothing; g_dropWrites makes file writes report success
// but store nothing (a write the card acknowledged and lost; Arduino's void
// File::close() cannot report a failed flush). g_lostTail drops the last bytes of each file
// written when it is closed (a final buffer the card acknowledged and lost at close).
// g_readOpenFails makes opening an existing file for reading fail (e.g. a transient error).
// Assumptions (a deliberate simplification, not a FAT durability claim): written bytes
// persist in order, a truncating open empties the file at once, rename is atomic and
// fails when the destination exists.
#pragma once
#include "Arduino.h"
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

#define FILE_READ "r"
#define FILE_WRITE "w"

struct PowerLoss {};
extern long g_stepBudget; // < 0: unlimited
extern long g_freeBytes;  // < 0: unlimited; at 0, file writes return 0 (card full)
extern bool g_dropWrites; // file writes report success but store nothing
extern long g_lostTail;   // bytes of each written file lost at close()
// < 0: every written byte is a step. N >= 0: only the first N bytes after each open are, so
// a cut can leave a file empty, partial or complete, without one cut point per byte.
extern long g_byteStepLimit;
extern std::function<bool(const std::string &from, const std::string &to)> g_renameFails;
extern std::function<bool(const std::string &path)> g_readOpenFails;
inline void spendStep() {
    if (g_stepBudget < 0) return;
    if (g_stepBudget == 0) throw PowerLoss{};
    g_stepBudget--;
}

struct FakeCard {
    std::map<std::string, std::vector<uint8_t>> files;
    std::set<std::string> dirs{"/"};
};
extern FakeCard g_card;

class File : public Stream {
public:
    File() = default;
    File(const std::string &path, bool writing, bool isDir)
        : path_(path), writing_(writing), isDir_(isDir), ok_(true) {
        if (isDir) {
            for (auto &kv : g_card.files)
                if (parentOf(kv.first) == path) children_.push_back(kv.first);
            for (auto &d : g_card.dirs)
                if (d != path && parentOf(d) == path) children_.push_back(d);
        }
    }
    explicit operator bool() const { return ok_; }
    bool isDirectory() const { return isDir_; }
    const char *name() const { return path_.c_str(); }
    size_t size() const {
        auto it = g_card.files.find(path_);
        return it == g_card.files.end() ? 0 : it->second.size();
    }
    void close() {
        if (ok_ && writing_ && g_lostTail > 0) {
            std::vector<uint8_t> &v = g_card.files[path_];
            v.resize(v.size() > (size_t)g_lostTail ? v.size() - g_lostTail : 0);
        }
        ok_ = false;
    }
    void flush() {}
    int read() override {
        auto it = g_card.files.find(path_);
        if (it == g_card.files.end() || pos_ >= it->second.size()) return -1;
        return it->second[pos_++];
    }
    int read(uint8_t *buf, size_t len) { return (int)readBytes((char *)buf, len); }
    size_t write(uint8_t c) override {
        if (!writing_) return 0;
        if (g_freeBytes == 0) return 0;
        if (g_byteStepLimit < 0 || written_ < (size_t)g_byteStepLimit) spendStep();
        written_++;
        if (g_freeBytes > 0) g_freeBytes--;
        if (!g_dropWrites) g_card.files[path_].push_back(c);
        return 1;
    }
    size_t write(const uint8_t *buf, size_t len) override { return Print::write(buf, len); }
    File openNextFile() {
        if (next_ >= children_.size()) return File();
        const std::string &p = children_[next_++];
        return File(p, false, g_card.dirs.count(p) > 0);
    }
    static std::string parentOf(const std::string &p) {
        size_t s = p.rfind('/');
        return s == 0 ? "/" : p.substr(0, s);
    }

private:
    std::string path_;
    bool writing_ = false, isDir_ = false, ok_ = false;
    size_t pos_ = 0, next_ = 0, written_ = 0;
    std::vector<std::string> children_;
};

class SDFS {
public:
    File open(const String &path, const char *mode = FILE_READ, bool create = false) {
        (void)create;
        std::string p = path.str();
        if (g_card.dirs.count(p)) return File(p, false, true);
        if (std::strcmp(mode, FILE_WRITE) == 0) {
            if (!g_card.dirs.count(File::parentOf(p))) return File();
            spendStep();
            g_card.files[p].clear(); // FILE_WRITE truncates on open
            return File(p, true, false);
        }
        if (!g_card.files.count(p)) return File();
        if (g_readOpenFails && g_readOpenFails(p)) return File();
        return File(p, false, false);
    }
    bool exists(const String &path) {
        return g_card.files.count(path.str()) || g_card.dirs.count(path.str());
    }
    bool mkdir(const String &path) {
        if (g_card.dirs.count(path.str())) return false;
        spendStep();
        g_card.dirs.insert(path.str());
        return true;
    }
    bool remove(const String &path) {
        if (!g_card.files.count(path.str())) return false;
        spendStep();
        g_card.files.erase(path.str());
        return true;
    }
    bool rename(const String &from, const String &to) {
        if (!g_card.files.count(from.str()) || exists(to)) return false;
        if (g_renameFails && g_renameFails(from.str(), to.str())) return false;
        spendStep();
        g_card.files[to.str()] = g_card.files[from.str()];
        g_card.files.erase(from.str());
        return true;
    }
};
extern SDFS SD;
