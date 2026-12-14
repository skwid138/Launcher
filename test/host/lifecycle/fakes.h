// Host fakes for the lifecycle engine: NOR flash and an SD card with power-cut and fault
// injection, and a portable SHA-256. These are deliberate simplifications, not device claims:
//  * flash: erase sets 0xFF per 4 KiB sector; program ANDs bytes (NOR 1 -> 0 only). Every
//    sector erase and every program call is one step; a cut tears the operation in progress
//    (TearMode) and throws PowerLoss.
//  * SD: files in a map, created only exclusively (as FatFs's FA_CREATE_NEW). Every create,
//    write chunk, remove and mkdir is one step; a cut keeps a prefix of the file being written.
//    Files written in the current boot session can revert at the next cut (SD-REVERT); at a
//    clean reboot they become durable (the barrier's assumption).
#pragma once
#include "lc_ports.h"
#include <cctype>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

struct PowerLoss {};

extern long g_budget; // steps before the cut; < 0 means never
inline void step() {
    if (g_budget < 0) return;
    if (g_budget == 0) throw PowerLoss{};
    --g_budget;
}

enum class TearMode { Prefix, Bits };

class FakeFlash : public lc::Flash {
public:
    explicit FakeFlash(size_t size) : mem(size, 0xFF) {}
    std::vector<uint8_t> mem;
    TearMode tear = TearMode::Prefix;
    bool failReads = false;
    std::function<bool(uint32_t, size_t)> failProgram;   // returns true to fail (no cut)
    std::function<bool(uint32_t)> failErase;             // returns true to fail a sector erase (no cut)
    std::function<bool(uint32_t, size_t)> ignoreProgram; // returns true: report success, change nothing
    std::function<void(uint32_t, size_t)> onWrite;       // observes every erase/program
    long erases = 0;
    std::map<uint32_t, long> sectorErases;

    bool read(uint32_t a, void *b, size_t n) override {
        if (failReads || a + n > mem.size()) return false;
        std::memcpy(b, mem.data() + a, n);
        return true;
    }
    bool erase(uint32_t a, uint32_t n) override {
        if (a % 0x1000 || n % 0x1000 || a + n > mem.size()) return false;
        if (onWrite) onWrite(a, n);
        for (uint32_t s = a; s < a + n; s += 0x1000) {
            if (failErase && failErase(s)) return false;
            try {
                step();
            } catch (PowerLoss &) {
                // A torn erase: part of the sector erased, the rest as it was.
                for (uint32_t i = 0; i < 0x1000; i += 2) mem[s + i] = 0xFF;
                throw;
            }
            std::fill(mem.begin() + s, mem.begin() + s + 0x1000, 0xFF);
            ++erases;
            ++sectorErases[s];
        }
        return true;
    }
    bool program(uint32_t a, const void *b, size_t n) override {
        if (a + n > mem.size()) return false;
        if (onWrite) onWrite(a, n);
        if (failProgram && failProgram(a, n)) return false;
        if (ignoreProgram && ignoreProgram(a, n)) return true;
        const uint8_t *src = static_cast<const uint8_t *>(b);
        try {
            step();
        } catch (PowerLoss &) {
            size_t k = n / 2;
            for (size_t i = 0; i < k; ++i) mem[a + i] &= src[i];
            if (tear == TearMode::Bits && k < n) mem[a + k] &= uint8_t(src[k] | 0x0F);
            throw;
        }
        for (size_t i = 0; i < n; ++i) mem[a + i] &= src[i];
        return true;
    }
};

class FakeSd : public lc::Storage {
public:
    std::map<std::string, std::vector<uint8_t>> files, durable;
    std::set<std::string> dirs{"/"};
    bool inserted = true;
    long free = -1;                                     // < 0 unlimited
    long cluster = 0;                                   // > 0: space is taken in whole clusters
    long lostTail = 0;                                  // bytes lost at close
    std::function<bool(const std::string &)> failWrite;   // the create fails (no cut), nothing made
    std::function<void(const std::string &)> onWrite;     // observes every create
    std::function<bool(const std::string &)> strayCreate; // the create fails after making an entry
    // The k-th write of the new file fails (k = its number of chunks: the close).
    std::function<bool(const std::string &, size_t)> failChunk;
    std::function<bool(const std::string &)> failRead;
    std::function<bool(const std::string &)> failRemove;   // fail (no cut) a remove of this path
    std::function<bool(const std::string &)> staleRemove;  // report a remove done but keep the file
    std::function<bool(const std::string &)> failList;     // fail a directory listing (I/O error)
    std::function<bool(const std::string &)> silentRemove; // remove the file but report a failure
    std::function<bool(const std::string &)> blindExists;  // exists() false although the file is there
    std::function<bool(const std::string &)> hideFromList; // a listing that reads as complete misses it
    // The device reports the card present once mounted, even after it is pulled (no card detect):
    // with this set, a pulled card stays "present" while every access to it fails.
    bool stickyMount = false;

    void settle() { durable = files; }
    // A power cut: with `revert`, every file written in this session returns to its durable state.
    void cut(bool revert) {
        if (revert) files = durable;
        else durable = files;
    }

    bool present() override { return inserted || stickyMount; }
    int64_t freeBytes() override { return free; }
    bool exists(const char *p) override {
        if (blindExists && blindExists(p)) return false;
        return inserted && (files.count(p) || dirs.count(p));
    }
    bool read(const char *p, lc::ByteSink &sink, uint32_t &size) override {
        if (!inserted || !files.count(p) || (failRead && failRead(p))) return false;
        const std::vector<uint8_t> &v = files[p];
        size = uint32_t(v.size());
        for (size_t i = 0; i < v.size(); i += 4096) {
            size_t n = std::min<size_t>(4096, v.size() - i);
            if (!sink.put(v.data() + i, n)) return false;
            if (!inserted) return false; // removed mid-read
        }
        return true;
    }
    // Exclusive, as FatFs's FA_CREATE_NEW: refused when the directory holds an entry of that name
    // in any case (FAT names ignore case); there is no call that writes into an existing file.
    // A create can fail before making anything (failWrite), after making an empty entry
    // (strayCreate: the device can't tell these apart), or at any write or the close of the new
    // file (failChunk, a full card, a pulled card), leaving that much of it.
    Created create(const char *p, lc::ByteSource &src, uint32_t len) override {
        if (!inserted) return Created::Refused;
        std::string path(p);
        if (!dirs.count(path.substr(0, path.rfind('/')))) return Created::Refused;
        if (onWrite) onWrite(path);
        if (taken(path) || (failWrite && failWrite(path))) return Created::Refused;
        step();
        files[path].clear();
        if (strayCreate && strayCreate(path)) return Created::Refused;
        std::vector<uint8_t> buf(4096);
        size_t k = 0;
        for (uint32_t done = 0; done < len; ++k) {
            size_t n = std::min<size_t>(4096, len - done);
            if (!src.get(buf.data(), n) || (failChunk && failChunk(path, k))) return Created::Partial;
            const long more = long(charge(files[path].size() + n) - charge(files[path].size()));
            if (free >= 0 && more > free) return Created::Partial; // card full: a short file remains
            step();
            files[path].insert(files[path].end(), buf.begin(), buf.begin() + n);
            if (free >= 0) free -= more;
            done += uint32_t(n);
            if (!inserted) return Created::Partial;
        }
        if (lostTail > 0) {
            auto &v = files[path];
            v.resize(v.size() > size_t(lostTail) ? v.size() - lostTail : 0);
        }
        return failChunk && failChunk(path, k) ? Created::Partial : Created::Written;
    }
    // An entry of this name in the same directory, file or directory, compared ignoring case.
    bool taken(const std::string &path) const {
        auto same = [&path](const std::string &other) {
            if (other.size() != path.size()) return false;
            for (size_t i = 0; i < path.size(); ++i)
                if (std::tolower((unsigned char)other[i]) != std::tolower((unsigned char)path[i]))
                    return false;
            return true;
        };
        for (const auto &kv : files)
            if (same(kv.first)) return true;
        for (const std::string &d : dirs)
            if (same(d)) return true;
        return false;
    }
    bool remove(const char *p) override {
        if (!inserted || !files.count(p)) return false;
        if (failRemove && failRemove(p)) return false;
        if (staleRemove && staleRemove(p)) return true;
        step();
        if (free >= 0) free += long(charge(files[p].size()));
        files.erase(p);
        return !(silentRemove && silentRemove(p));
    }
    // Space a file of `n` bytes takes: whole clusters when `cluster` is set (FAT), else bytes.
    size_t charge(size_t n) const {
        if (cluster <= 0) return n;
        return (n + size_t(cluster) - 1) / size_t(cluster) * size_t(cluster);
    }
    bool makeDirs(const char *p) override {
        if (!inserted) return false;
        std::string path(p);
        for (size_t i = 1; i <= path.size(); ++i) {
            if (i == path.size() || path[i] == '/') {
                std::string d = path.substr(0, i);
                if (!dirs.count(d)) {
                    step();
                    dirs.insert(d);
                }
            }
        }
        return true;
    }
    bool list(const char *dir, NameVisitor &v) override {
        if (!inserted || !dirs.count(dir) || (failList && failList(dir))) return false;
        std::string prefix = std::string(dir) + "/";
        // FAT lists in directory-entry order, not sorted: hand names out newest-first-ish
        // (reverse), so nothing can rely on order.
        for (auto it = files.rbegin(); it != files.rend(); ++it)
            if (it->first.compare(0, prefix.size(), prefix) == 0 &&
                it->first.find('/', prefix.size()) == std::string::npos &&
                !(hideFromList && hideFromList(it->first)))
                v.visit(it->first.c_str() + prefix.size());
        return true;
    }
};

// Portable SHA-256 (FIPS 180-4), checked against the standard test vectors in the suite.
class Sha256 : public lc::Hasher {
public:
    void begin() override {
        static const uint32_t init[8] = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
        };
        std::memcpy(h_, init, sizeof h_);
        len_ = 0;
        fill_ = 0;
        active_ = true;
    }
    void update(const uint8_t *d, size_t n) override {
        if (!active_) throw "hasher used without begin()";
        len_ += n;
        while (n--) {
            buf_[fill_++] = *d++;
            if (fill_ == 64) {
                block(buf_);
                fill_ = 0;
            }
        }
    }
    long failAfter = -1; // fail the n-th finish() from now (0: the next one)
    bool finish(lc::Digest &out) override {
        if (!active_) throw "hasher finished without begin()";
        uint64_t bits = len_ * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        pad = 0;
        while (fill_ != 56) update(&pad, 1);
        for (int i = 7; i >= 0; --i) {
            uint8_t b = uint8_t(bits >> (8 * i));
            update(&b, 1);
        }
        for (int i = 0; i < 8; ++i)
            for (int k = 0; k < 4; ++k) out.b[4 * i + k] = uint8_t(h_[i] >> (24 - 8 * k));
        active_ = false;
        if (failAfter == 0) {
            std::memset(out.b, 0, sizeof out.b);
            return false;
        }
        if (failAfter > 0) --failAfter;
        return true;
    }

private:
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const uint8_t *p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 |
                   p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
        h_[5] += f;
        h_[6] += g;
        h_[7] += h;
    }
    uint32_t h_[8];
    uint8_t buf_[64];
    uint64_t len_ = 0;
    size_t fill_ = 0;
    bool active_ = false;
};
