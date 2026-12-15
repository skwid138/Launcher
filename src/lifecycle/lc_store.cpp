#if defined(LAUNCHER_LIFECYCLE)
#include "lc_store.h"
#include <ArduinoJson.h>
#include <cctype>
#include <cstdio>

namespace lc {

namespace {
bool idChar(char c, bool edge) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return true;
    return edge ? c == '_' || c == '-' : c == '.' || c == '_' || c == '-';
}

bool validImageFile(const char *f) {
    size_t n = f ? std::strlen(f) : 0;
    if (n < 5 || n > 64 || std::strcmp(f + n - 4, ".bin") != 0 || f[0] == '.') return false;
    for (size_t i = 0; i < n; ++i) {
        char c = f[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                  c == '_' || c == '+' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool onlyKeys(JsonObjectConst o, const char *const *keys, size_t n) {
    for (JsonPairConst kv : o) {
        bool known = false;
        for (size_t i = 0; i < n && !known; ++i) known = std::strcmp(kv.key().c_str(), keys[i]) == 0;
        if (!known) return false;
    }
    return true;
}

bool copyText(char *dst, size_t cap, JsonVariantConst v) {
    if (!v.is<const char *>()) return false;
    const char *s = v.as<const char *>();
    size_t n = std::strlen(s);
    if (n == 0 || n >= cap) return false;
    std::memcpy(dst, s, n + 1);
    return true;
}

bool getU32(JsonVariantConst v, uint32_t &out) {
    if (!v.is<uint32_t>()) return false;
    out = v.as<uint32_t>();
    return true;
}

bool getBool(JsonVariantConst v, bool &out) {
    if (!v.is<bool>()) return false;
    out = v.as<bool>();
    return true;
}

class BufferSink : public ByteSink {
public:
    BufferSink(char *buf, size_t cap) : buf_(buf), cap_(cap) {}
    bool put(const uint8_t *d, size_t n) override {
        if (len_ + n >= cap_) return false;
        std::memcpy(buf_ + len_, d, n);
        len_ += n;
        return true;
    }
    size_t len_ = 0;

private:
    char *buf_;
    size_t cap_;
};

class HashSink : public ByteSink {
public:
    explicit HashSink(Hasher &h) : h_(h) { h_.begin(); }
    bool put(const uint8_t *d, size_t n) override {
        h_.update(d, n);
        return true;
    }

private:
    Hasher &h_;
};

class TextSource : public ByteSource {
public:
    explicit TextSource(const char *s) : s_(s) {}
    bool get(uint8_t *d, size_t n) override {
        std::memcpy(d, s_ + pos_, n);
        pos_ += n;
        return true;
    }

private:
    const char *s_;
    size_t pos_ = 0;
};

// Strict text for manifests. ArduinoJson reads more than RFC 8259 JSON, and reads some of it
// differently from a strict reader: it accepts single quotes, unquoted keys, "+1", "01", raw
// control characters, invalid UTF-8 and anything after the first value; "\u0000" puts a NUL in a
// string (which every strlen then cuts); an unpaired surrogate escape is dropped or read as another
// character; a repeated key keeps its last value. So a manifest is scanned first and refused
// unless it is one strict JSON object: the loader then reads what a strict checker approved.

// The length of the UTF-8 sequence at s[0..n), or 0 when it is not the shortest form of a scalar
// value (overlong forms, surrogates, code points above U+10FFFF and cut sequences are refused).
size_t utf8Length(const uint8_t *s, size_t n) {
    const uint8_t c = s[0];
    if (c < 0x80) return 1;
    const size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if (c < 0xC2 || c > 0xF4 || len > n) return 0;
    uint32_t cp = c & (0x7F >> len);
    for (size_t i = 1; i < len; ++i) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (s[i] & 0x3F);
    }
    const bool overlong = (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000);
    if (overlong || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return len;
}

// The code unit of the "\uXXXX" escape at s[i], or -1 when there is none.
long escapedUnit(const char *s, size_t n, size_t i) {
    if (i + 6 > n || s[i] != '\\' || s[i + 1] != 'u') return -1;
    long v = 0;
    for (size_t k = i + 2; k < i + 6; ++k) {
        const char c = s[k];
        const int x = (c >= '0' && c <= '9')   ? c - '0'
                      : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                      : (c >= 'A' && c <= 'F') ? c - 'A' + 10
                                               : -1;
        if (x < 0) return -1;
        v = v * 16 + x;
    }
    return v;
}

// The index just past the string that opens at s[i] (a '"'), or 0 when it is not a strict JSON
// string: a raw control character, invalid UTF-8, an unknown escape, an escaped NUL or an unpaired
// surrogate refuses it.
size_t stringEnd(const char *s, size_t n, size_t i) {
    for (++i; i < n;) {
        const uint8_t c = uint8_t(s[i]);
        if (c == '"') return i + 1;
        if (c < 0x20) return 0;
        if (c != '\\') {
            const size_t len = utf8Length(reinterpret_cast<const uint8_t *>(s) + i, n - i);
            if (len == 0) return 0;
            i += len;
            continue;
        }
        if (i + 1 < n && s[i + 1] != '\0' && std::strchr("\"\\/bfnrt", s[i + 1])) {
            i += 2;
            continue;
        }
        const long u = escapedUnit(s, n, i);
        if (u <= 0 || (u >= 0xDC00 && u <= 0xDFFF)) return 0; // no NUL, no low surrogate alone
        i += 6;
        if (u >= 0xD800 && u <= 0xDBFF) { // a high surrogate: its low half must follow at once
            const long low = escapedUnit(s, n, i);
            if (low < 0xDC00 || low > 0xDFFF) return 0;
            i += 6;
        }
    }
    return 0;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// The index just past the RFC 8259 number at s[i], or 0 when there is none.
size_t numberEnd(const char *s, size_t n, size_t i) {
    if (i < n && s[i] == '-') ++i;
    if (i >= n || !isDigit(s[i])) return 0;
    if (s[i++] != '0')
        while (i < n && isDigit(s[i])) ++i;
    if (i < n && s[i] == '.') {
        if (++i >= n || !isDigit(s[i])) return 0;
        while (i < n && isDigit(s[i])) ++i;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        if (++i < n && (s[i] == '+' || s[i] == '-')) ++i;
        if (i >= n || !isDigit(s[i])) return 0;
        while (i < n && isDigit(s[i])) ++i;
    }
    return i;
}

// The number of keys in s[0..n) (all its objects' together) when it is exactly one strict JSON
// object, nested at most 32 levels deep, with only JSON whitespace around it; -1 otherwise.
long strictObjectKeys(const char *s, size_t n) {
    enum { Value, ValueOrEnd, Key, KeyOrEnd, Colon, Next, Done } want = Value;
    uint32_t objects = 0; // bit d set: the container at depth d + 1 is an object
    unsigned depth = 0;
    long keys = 0;
    for (size_t i = 0;;) {
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
        if (i == n) return want == Done ? keys : -1;
        const char c = s[i];
        const bool inObject = depth > 0 && (objects >> (depth - 1) & 1);
        size_t end = 0;
        switch (want) {
        case Done:
            return -1; // something after the object
        case Colon:
            if (c != ':') return -1;
            ++i;
            want = Value;
            continue;
        case Key:
        case KeyOrEnd:
            if (c == '"') {
                if ((i = stringEnd(s, n, i)) == 0) return -1;
                ++keys;
                want = Colon;
                continue;
            }
            if (want == Key || c != '}') return -1;
            break; // an empty object closes
        case Next:
            if (c == ',') {
                ++i;
                want = inObject ? Key : Value;
                continue;
            }
            if (c != (inObject ? '}' : ']')) return -1;
            break;
        case Value:
        case ValueOrEnd:
            if (want == ValueOrEnd && c == ']') break; // an empty array closes
            if (depth == 0 && c != '{') return -1;     // the top level is an object
            if (c == '{' || c == '[') {
                if (depth == 32) return -1;
                objects = (objects & ~(uint32_t(1) << depth)) | (uint32_t(c == '{') << depth);
                ++depth;
                ++i;
                want = c == '{' ? KeyOrEnd : ValueOrEnd;
                continue;
            }
            if (c == '"') {
                end = stringEnd(s, n, i);
            } else if (c == '-' || isDigit(c)) {
                end = numberEnd(s, n, i);
            } else if (c == 't' || c == 'f' || c == 'n') {
                const char *word = c == 't' ? "true" : c == 'f' ? "false" : "null";
                const size_t len = std::strlen(word);
                if (n - i >= len && std::memcmp(s + i, word, len) == 0) end = i + len;
            }
            if (end == 0) return -1;
            i = end;
            want = Next;
            continue;
        }
        // The innermost container closes.
        ++i;
        --depth;
        want = depth == 0 ? Done : Next;
    }
}

const char *const kManifestKeys[] = {"schema", "app_id", "name", "version", "image", "data", "admission"};
const char *const kImageKeys[] = {"file", "size", "sha256"};
const char *const kDataKeys[] = {"label", "subtype", "size", "fs", "format"};
const char *const kAdmissionKeys[] = {"fs_only", "nvs_state", "raw_flash", "self_update"};
const char *const kSidecarKeys[] = {
    "schema", "app_id", "format", "label", "subtype", "size", "gen", "sha256", "session"
};
#define LC_COUNT(a) (sizeof(a) / sizeof((a)[0]))
} // namespace

bool validAppId(const char *id) {
    size_t n = id ? std::strlen(id) : 0;
    if (n == 0 || n > kIdMax) return false;
    if (!((id[0] >= 'a' && id[0] <= 'z') || (id[0] >= '0' && id[0] <= '9'))) return false;
    for (size_t i = 1; i < n; ++i)
        if (!idChar(id[i], i == n - 1)) return false;
    return true;
}

bool validFormat(const char *f) {
    size_t n = f ? std::strlen(f) : 0;
    if (n == 0 || n > kFormatMax) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = f[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '_' || c == '+' || c == '-'))
            return false;
    }
    return true;
}

bool hexToDigest(const char *hex, Digest &out) {
    if (!hex || std::strlen(hex) != 64) return false;
    for (int i = 0; i < 32; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            char c = hex[2 * i + k];
            int x = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (x < 0) return false;
            v = v * 16 + x;
        }
        out.b[i] = uint8_t(v);
    }
    return true;
}

void digestToHex(const Digest &d, char out[65]) {
    static const char *h = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[2 * i] = h[d.b[i] >> 4];
        out[2 * i + 1] = h[d.b[i] & 15];
    }
    out[64] = '\0';
}

Status parseManifest(const char *json, size_t len, const char *app, Manifest &m) {
    std::memset(&m, 0, sizeof m);
    if (len > kManifestMax) return Status::ManifestInvalid; // bounds the scan and the document
    // Every key of the four objects is required and no other is allowed, so a manifest names each
    // exactly once: more keys in the text means a repeated one (ArduinoJson keeps only its last) or one
    // not allowed. Any count but that one is refused before ArduinoJson allocates for the text.
    const long keys = strictObjectKeys(json, len);
    const size_t members = LC_COUNT(kManifestKeys) + LC_COUNT(kImageKeys) + LC_COUNT(kDataKeys) +
                           LC_COUNT(kAdmissionKeys);
    if (keys < 0 || size_t(keys) != members) return Status::ManifestInvalid;
    JsonDocument doc;
    if (deserializeJson(doc, json, len)) return Status::ManifestInvalid;
    JsonObjectConst root = doc.as<JsonObjectConst>();
    JsonObjectConst image = root["image"].as<JsonObjectConst>();
    JsonObjectConst data = root["data"].as<JsonObjectConst>();
    JsonObjectConst adm = root["admission"].as<JsonObjectConst>();
    if (root.isNull() || image.isNull() || data.isNull() || adm.isNull()) return Status::ManifestInvalid;
    if (!onlyKeys(root, kManifestKeys, LC_COUNT(kManifestKeys)) ||
        !onlyKeys(image, kImageKeys, LC_COUNT(kImageKeys)) ||
        !onlyKeys(data, kDataKeys, LC_COUNT(kDataKeys)) ||
        !onlyKeys(adm, kAdmissionKeys, LC_COUNT(kAdmissionKeys)))
        return Status::ManifestInvalid;
    uint32_t schema = 0, subtype = 0;
    char format[kFormatMax + 2] = {0};
    const char *id = root["app_id"].is<const char *>() ? root["app_id"].as<const char *>() : nullptr;
    bool ok = getU32(root["schema"], schema) && schema == 1 && validAppId(id) && m.app.set(id) &&
              copyText(m.name, sizeof m.name, root["name"]) && root["version"].is<const char *>() &&
              copyText(m.imageFile, sizeof m.imageFile, image["file"]) && validImageFile(m.imageFile) &&
              getU32(image["size"], m.imageSize) && m.imageSize > 0 && image["sha256"].is<const char *>() &&
              hexToDigest(image["sha256"].as<const char *>(), m.imageSha) &&
              copyText(m.dataLabel, sizeof m.dataLabel, data["label"]) && getU32(data["subtype"], subtype) &&
              subtype <= 0xFE && getU32(data["size"], m.dataSize) &&
              copyText(m.dataFs, sizeof m.dataFs, data["fs"]) &&
              (!std::strcmp(m.dataFs, "littlefs") || !std::strcmp(m.dataFs, "spiffs") ||
               !std::strcmp(m.dataFs, "fat")) &&
              copyText(format, sizeof format, data["format"]) && validFormat(format) &&
              m.format.set(format) && getBool(adm["fs_only"], m.fsOnly) &&
              getBool(adm["nvs_state"], m.nvsState) && getBool(adm["raw_flash"], m.rawFlash) &&
              getBool(adm["self_update"], m.selfUpdate);
    if (!ok) return Status::ManifestInvalid;
    m.dataSubtype = uint8_t(subtype);
    // The directory name is the identity the caller asked for; the file must agree.
    if (!m.app.equals(app)) return Status::ManifestInvalid;
    return Status::Ok;
}

bool admitted(const Manifest &m) { return m.fsOnly && !m.nvsState && !m.rawFlash && !m.selfUpdate; }

bool dataShapeMatches(const Manifest &m, const Region &data) {
    return std::strncmp(m.dataLabel, data.label, 16) == 0 && m.dataSubtype == data.subtype &&
           m.dataSize == data.size;
}

void Library::genPath(char *out, const char *app, uint32_t gen, const char *ext) {
    std::snprintf(out, kPathMax, "/lc/state/%s/%08lx%s", app, (unsigned long)gen, ext);
}

Status Library::gone(Status s) { return sd_.present() ? s : Status::NoSd; }

// A failed attempt's own file: removed so it neither fills the card nor looks like a copy.
Status Library::dropFile(const char *path) {
    sd_.remove(path);
    return gone(Status::CaptureFailed);
}

Status Library::readSmall(const char *path, char *buf, size_t cap, size_t &len) {
    if (!sd_.present()) return Status::NoSd;
    BufferSink sink(buf, cap);
    uint32_t size = 0;
    if (!sd_.read(path, sink, size) || sink.len_ != size) return gone(Status::PackageMissing);
    buf[sink.len_] = '\0';
    len = sink.len_;
    return Status::Ok;
}

Status Library::hashFile(const char *path, Digest &d, uint32_t &size) {
    HashSink sink(sha_);
    if (!sd_.read(path, sink, size)) {
        Digest unused;
        sha_.finish(unused); // close the hash; the result is never used
        return gone(Status::PackageMissing);
    }
    return sha_.finish(d) ? Status::Ok : Status::VerifyFailed;
}

Status Library::loadManifest(const char *app, Manifest &out) {
    if (!validAppId(app)) return Status::ManifestInvalid;
    char path[kPathMax];
    std::snprintf(path, sizeof path, "/lc/pkg/%s/manifest.json", app);
    char buf[kManifestMax + 1];
    size_t len = 0;
    Status s = readSmall(path, buf, sizeof buf, len);
    if (s != Status::Ok) return s;
    return parseManifest(buf, len, app, out);
}

Status Library::verifyImageFile(const Manifest &m) {
    if (!sd_.present()) return Status::NoSd;
    char path[kPathMax];
    std::snprintf(path, sizeof path, "/lc/pkg/%s/%s", m.app.s, m.imageFile);
    Digest d;
    uint32_t size = 0;
    if (hashFile(path, d, size) != Status::Ok) return Status::PackageMissing;
    return size == m.imageSize && d == m.imageSha ? Status::Ok : Status::PackageCorrupt;
}

Status Library::readImage(const Manifest &m, ByteSink &sink) {
    if (!sd_.present()) return Status::NoSd;
    char path[kPathMax];
    std::snprintf(path, sizeof path, "/lc/pkg/%s/%s", m.app.s, m.imageFile);
    uint32_t size = 0;
    if (!sd_.read(path, sink, size)) return gone(Status::PackageMissing);
    return size == m.imageSize ? Status::Ok : Status::PackageCorrupt;
}

Status Library::readSidecar(const char *app, uint32_t gen, const Region &data, Generation &out) {
    if (!sd_.present()) return Status::NoSd;
    char path[kPathMax];
    genPath(path, app, gen, ".json");
    char buf[512];
    size_t len = 0;
    if (readSmall(path, buf, sizeof buf, len) != Status::Ok) return gone(Status::NoGeneration);
    JsonDocument doc;
    // One reader type for every JSON the lifecycle parses: each one is a template instance.
    if (deserializeJson(doc, static_cast<const char *>(buf), len)) return Status::GenerationCorrupt;
    JsonObjectConst o = doc.as<JsonObjectConst>();
    uint32_t schema = 0, subtype = 0, size = 0, g = 0, session = 0;
    char label[17] = {0};
    char format[kFormatMax + 2] = {0};
    Digest sha;
    bool ok = !o.isNull() && onlyKeys(o, kSidecarKeys, LC_COUNT(kSidecarKeys)) &&
              getU32(o["schema"], schema) && schema == 1 && o["app_id"].is<const char *>() &&
              std::strcmp(o["app_id"].as<const char *>(), app) == 0 &&
              copyText(format, sizeof format, o["format"]) && validFormat(format) &&
              copyText(label, sizeof label, o["label"]) && getU32(o["subtype"], subtype) &&
              getU32(o["size"], size) && getU32(o["gen"], g) && g == gen && getU32(o["session"], session) &&
              o["sha256"].is<const char *>() && hexToDigest(o["sha256"].as<const char *>(), sha);
    if (!ok) return Status::GenerationCorrupt;
    if (std::strncmp(label, data.label, 16) != 0 || subtype != data.subtype || size != data.size)
        return Status::StateIncompatible;
    out.gen = gen;
    out.sha = sha;
    out.size = size;
    out.session = session;
    out.format.set(format);
    return Status::Ok;
}

Status Library::verifyGeneration(const char *app, uint32_t gen, const Region &data, Generation &out) {
    Generation g;
    Status s = readSidecar(app, gen, data, g);
    if (s != Status::Ok) return s;
    char path[kPathMax];
    genPath(path, app, gen, ".bin");
    Digest d;
    uint32_t fileSize = 0;
    if (hashFile(path, d, fileSize) != Status::Ok || fileSize != g.size || d != g.sha)
        return gone(Status::GenerationCorrupt);
    out = g;
    return Status::Ok;
}

namespace {
// Names compared as FAT compares them: ignoring (ASCII) case. FatFs opens, creates and removes a
// file whatever case its name is given in, so every reading of the card's names folds case too.
bool sameName(const char *a, const char *b) {
    for (; *a && *b; ++a, ++b)
        if (std::tolower((unsigned char)*a) != std::tolower((unsigned char)*b)) return false;
    return *a == *b;
}

// Calls fn(number, isJson) for every "<8 hex>.bin" / "<8 hex>.json" name in a directory.
template <typename F> struct NumberVisitor : Storage::NameVisitor {
    F fn;
    explicit NumberVisitor(F f) : fn(f) {}
    void visit(const char *name) override {
        const char *slash = std::strrchr(name, '/');
        const char *base = slash ? slash + 1 : name;
        const size_t n = std::strlen(base);
        const bool json = n == 13 && sameName(base + 8, ".json");
        const bool bin = n == 12 && sameName(base + 8, ".bin");
        if (!json && !bin) return;
        uint32_t v = 0;
        for (int i = 0; i < 8; ++i) {
            char c = char(std::tolower((unsigned char)base[i]));
            int x = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (x < 0) return;
            v = v * 16 + uint32_t(x);
        }
        fn(v, json);
    }
};
template <typename F> NumberVisitor<F> numbers(F f) { return NumberVisitor<F>(f); }
} // namespace

bool Library::listGenerations(const char *app, std::vector<uint32_t> &out) {
    out.clear();
    char dir[kPathMax];
    std::snprintf(dir, sizeof dir, "/lc/state/%s", app);
    auto visitor = numbers([&out](uint32_t v, bool json) {
        if (json) out.push_back(v);
    });
    if (!sd_.list(dir, visitor)) return false;
    for (size_t i = 1; i < out.size(); ++i)
        for (size_t j = i; j > 0 && out[j - 1] > out[j]; --j) std::swap(out[j - 1], out[j]);
    return true;
}

bool Library::highestNumber(const char *app, uint32_t &top) {
    top = 0;
    char dir[kPathMax];
    std::snprintf(dir, sizeof dir, "/lc/state/%s", app);
    // From a listing only: exists() reads an I/O error as "absent". A directory that isn't there
    // fails the listing too, and the caller keeps the record's own next number.
    auto visitor = numbers([&top](uint32_t v, bool) {
        if (v > top) top = v;
    });
    return sd_.list(dir, visitor);
}

bool Library::unfinishedCopies(const char *app, std::vector<uint32_t> &out) {
    out.clear();
    char dir[kPathMax];
    std::snprintf(dir, sizeof dir, "/lc/state/%s", app);
    if (!sd_.exists(dir)) return true;
    std::vector<uint32_t> bins, jsons;
    auto visitor = numbers([&](uint32_t v, bool json) { (json ? jsons : bins).push_back(v); });
    if (!sd_.list(dir, visitor)) return false;
    for (uint32_t b : bins) {
        bool paired = false;
        for (uint32_t j : jsons) paired = paired || j == b;
        if (!paired) out.push_back(b);
    }
    for (size_t i = 1; i < out.size(); ++i)
        for (size_t j = i; j > 0 && out[j - 1] > out[j]; --j) std::swap(out[j - 1], out[j]);
    return true;
}

bool Library::copySize(const char *app, uint32_t gen, uint32_t &size) {
    struct Count : ByteSink {
        uint32_t n = 0;
        bool put(const uint8_t *, size_t len) override {
            n += uint32_t(len);
            return true;
        }
    } count;
    char path[kPathMax];
    genPath(path, app, gen, ".bin");
    if (!sd_.read(path, count, size)) return false;
    return count.n == size;
}

Status Library::readGeneration(const char *app, uint32_t gen, ByteSink &sink, uint32_t &size) {
    if (!sd_.present()) return Status::NoSd;
    char path[kPathMax];
    genPath(path, app, gen, ".bin");
    return sd_.read(path, sink, size) ? Status::Ok : gone(Status::GenerationCorrupt);
}

Status Library::writeGeneration(
    const char *app, uint32_t gen, const Format &format, const Region &data, ByteSource &src,
    const Digest &sha, uint32_t session
) {
    if (!sd_.present()) return Status::NoSd;
    char dir[kPathMax], bin[kPathMax], side[kPathMax];
    std::snprintf(dir, sizeof dir, "/lc/state/%s", app);
    genPath(bin, app, gen, ".bin");
    genPath(side, app, gen, ".json");
    if (!sd_.makeDirs(dir)) return gone(Status::CaptureFailed);
    // A number is used once: never write over a copy, or the sidecar of one, already there. Only a
    // complete listing shows a name free (exists() reads an I/O error as "absent"). The creates are
    // exclusive besides, so a name the listing missed is refused too, and only a file this call
    // created is ever removed again.
    bool hasSide = true, hasCopy = true;
    if (!filesOnCard(app, gen, hasSide, hasCopy) || hasSide || hasCopy) return gone(Status::CaptureFailed);
    const Storage::Created copy = sd_.create(bin, src, data.size);
    if (copy == Storage::Created::Refused) return gone(Status::CaptureFailed);
    if (copy != Storage::Created::Written) return dropFile(bin);
    // Read the file back in full: what the card returns must be what flash held.
    Digest back;
    uint32_t size = 0;
    if (hashFile(bin, back, size) != Status::Ok || size != data.size || back != sha) return dropFile(bin);
    char hex[65];
    digestToHex(sha, hex);
    char json[400];
    int n = std::snprintf(
        json,
        sizeof json,
        "{\"schema\":1,\"app_id\":\"%s\",\"format\":\"%s\",\"label\":\"%s\",\"subtype\":%u,\"size\":%lu,"
        "\"gen\":%lu,\"sha256\":\"%s\",\"session\":%lu}",
        app,
        format.s,
        data.label,
        unsigned(data.subtype),
        (unsigned long)data.size,
        (unsigned long)gen,
        hex,
        (unsigned long)session
    );
    if (n <= 0 || size_t(n) >= sizeof json) return dropFile(bin);
    TextSource text(json);
    const Storage::Created sidecar = sd_.create(side, text, uint32_t(n));
    if (sidecar == Storage::Created::Refused) return dropFile(bin); // the copy is ours, the name not
    Generation g;
    if (sidecar != Storage::Created::Written || verifyGeneration(app, gen, data, g) != Status::Ok ||
        g.sha != sha || g.format != format) {
        // Both files are this call's own: the sidecar goes first, the copy only once it is gone.
        removeGeneration(app, gen);
        return gone(Status::CaptureFailed);
    }
    return Status::Ok;
}

bool Library::filesOnCard(const char *app, uint32_t gen, bool &sidecar, bool &copy) {
    sidecar = copy = false;
    char dir[kPathMax], side[kPathMax], bin[kPathMax];
    std::snprintf(dir, sizeof dir, "/lc/state/%s", app);
    genPath(side, app, gen, ".json");
    genPath(bin, app, gen, ".bin");
    const char *sideName = std::strrchr(side, '/') + 1, *binName = std::strrchr(bin, '/') + 1;
    struct Match : Storage::NameVisitor {
        const char *side, *bin;
        bool &hasSide, &hasBin;
        Match(const char *s, const char *b, bool &hs, bool &hb) : side(s), bin(b), hasSide(hs), hasBin(hb) {}
        void visit(const char *name) override {
            const char *slash = std::strrchr(name, '/');
            const char *base = slash ? slash + 1 : name;
            hasSide = hasSide || sameName(base, side);
            hasBin = hasBin || sameName(base, bin);
        }
    } match(sideName, binName, sidecar, copy);
    return sd_.list(dir, match);
}

bool Library::removeGeneration(const char *app, uint32_t gen, bool *sidecarGone) {
    // Only a complete listing is evidence: on the device exists() reads an I/O error as "absent".
    // The sidecar goes first (without it the file is no longer a generation), and the copy is
    // touched only once a listing shows the sidecar gone: a sidecar left without its copy would
    // name a saved state that no longer exists.
    bool side = false, copy = false;
    char path[kPathMax];
    if (sidecarGone) *sidecarGone = false;
    if (!filesOnCard(app, gen, side, copy)) return false;
    if (side) {
        genPath(path, app, gen, ".json");
        if (!sd_.remove(path) || !filesOnCard(app, gen, side, copy) || side) return false;
    }
    if (sidecarGone) *sidecarGone = true;
    if (copy) {
        genPath(path, app, gen, ".bin");
        if (!sd_.remove(path) || !filesOnCard(app, gen, side, copy) || copy) return false;
    }
    return true;
}

} // namespace lc
#endif
