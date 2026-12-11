#if defined(LAUNCHER_LIFECYCLE)
#include "lc_record.h"
#include <memory>
#include <new>

namespace lc {

namespace {
const uint8_t kMagic[4] = {'L', 'C', 'R', '1'};
// The encoding below is a persisted format (golden test in the host suite). Any change to it,
// field order or sizes included, bumps the version; a copy with another version is never
// decoded: an older Launcher meeting a newer record refuses it (corrupt: host recovery) rather
// than guess.
constexpr uint16_t kVersion = 1;
constexpr size_t kHeader = 12; // magic, version, payload length, seq

struct Out {
    uint8_t *p;
    size_t n;
    void u8(uint8_t v) { p[n++] = v; }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) p[n++] = uint8_t(v >> (8 * i));
    }
    void bytes(const void *v, size_t len) {
        std::memcpy(p + n, v, len);
        n += len;
    }
};

struct In {
    const uint8_t *p;
    size_t n, end;
    bool ok = true;
    uint8_t u8() {
        if (n + 1 > end) return ok = false, 0;
        return p[n++];
    }
    uint32_t u32() {
        if (n + 4 > end) return ok = false, 0;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(p[n++]) << (8 * i);
        return v;
    }
    void bytes(void *v, size_t len) {
        if (n + len > end) {
            ok = false;
            return;
        }
        std::memcpy(v, p + n, len);
        n += len;
    }
    template <size_t N> void text(Text<N> &t, bool (*valid)(const char *)) {
        bytes(t.s, sizeof t.s);
        if (!ok) return;
        if (t.s[N] != '\0' || (!t.empty() && !valid(t.s))) ok = false;
        // Bytes after the terminator must be zero, so one record has one encoding.
        for (size_t i = std::strlen(t.s); ok && i <= N; ++i)
            if (t.s[i] != '\0') ok = false;
    }
    template <typename E> E en(uint8_t max) {
        uint8_t v = u8();
        if (v > max) ok = false;
        return static_cast<E>(v);
    }
};

void putGen(Out &o, const GenRef &g) {
    o.u32(g.gen);
    o.bytes(g.sha.b, 32);
}
void getGen(In &in, GenRef &g) {
    g.gen = in.u32();
    in.bytes(g.sha.b, 32);
}
} // namespace

void clearRecord(Record &r) { std::memset(&r, 0, sizeof r); }

size_t RecordStore::encode(const Record &r, uint8_t *out) {
    Out o{out, 0};
    o.bytes(kMagic, 4);
    o.u32(0); // version and payload length, patched below
    o.u32(r.seq);
    o.bytes(fingerprint_.b, 32);
    o.u32(r.nextGen);
    o.u8(uint8_t(r.slot.state));
    o.bytes(r.slot.app.s, sizeof r.slot.app.s);
    o.bytes(r.slot.image.b, 32);
    o.u32(r.slot.imageSize);
    o.u8(uint8_t(r.data.state));
    o.bytes(r.data.owner.s, sizeof r.data.owner.s);
    o.bytes(r.data.format.s, sizeof r.data.format.s);
    o.u8(uint8_t(r.op.phase));
    o.u8(uint8_t(r.op.choice));
    o.bytes(r.op.target.s, sizeof r.op.target.s);
    o.bytes(r.op.targetImage.b, 32);
    o.u32(r.op.targetImageSize);
    o.bytes(r.op.targetFormat.s, sizeof r.op.targetFormat.s);
    o.bytes(r.op.outgoing.s, sizeof r.op.outgoing.s);
    o.bytes(r.op.outgoingImage.b, 32);
    o.u32(r.op.outgoingImageSize);
    putGen(o, r.op.capture);
    o.u32(r.op.captureSession);
    putGen(o, r.op.restore);
    for (const LatestMark &m : r.marks) {
        o.bytes(m.app.s, sizeof m.app.s);
        putGen(o, m.gen);
    }
    const size_t payload = o.n - kHeader;
    out[4] = uint8_t(kVersion);
    out[5] = uint8_t(kVersion >> 8);
    out[6] = uint8_t(payload);
    out[7] = uint8_t(payload >> 8);
    Digest d;
    sha_.begin();
    sha_.update(out, o.n);
    if (!sha_.finish(d)) return 0;
    o.bytes(d.b, 32);
    return o.n;
}

bool RecordStore::decode(const uint8_t *raw, Record &r, bool &foreign, bool &hashError) {
    foreign = false;
    if (std::memcmp(raw, kMagic, 4) != 0) return false;
    const uint16_t version = uint16_t(raw[4] | raw[5] << 8);
    const size_t payload = size_t(raw[6] | raw[7] << 8);
    if (version != kVersion || kHeader + payload + 32 > kBytes) return false;
    Digest want, got;
    std::memcpy(want.b, raw + kHeader + payload, 32);
    sha_.begin();
    sha_.update(raw, kHeader + payload);
    if (!sha_.finish(got)) {
        hashError = true;
        return false;
    }
    if (want != got) return false;

    clearRecord(r);
    In in{raw, 8, kHeader + payload};
    r.seq = in.u32();
    Digest fp;
    in.bytes(fp.b, 32);
    r.nextGen = in.u32();
    r.slot.state = in.en<SlotState>(2);
    in.text(r.slot.app, validAppId);
    in.bytes(r.slot.image.b, 32);
    r.slot.imageSize = in.u32();
    r.data.state = in.en<DataState>(2);
    in.text(r.data.owner, validAppId);
    in.text(r.data.format, validFormat);
    r.op.phase = in.en<Phase>(4);
    r.op.choice = in.en<Choice>(3);
    in.text(r.op.target, validAppId);
    in.bytes(r.op.targetImage.b, 32);
    r.op.targetImageSize = in.u32();
    in.text(r.op.targetFormat, validFormat);
    in.text(r.op.outgoing, validAppId);
    in.bytes(r.op.outgoingImage.b, 32);
    r.op.outgoingImageSize = in.u32();
    getGen(in, r.op.capture);
    r.op.captureSession = in.u32();
    getGen(in, r.op.restore);
    for (LatestMark &m : r.marks) {
        in.text(m.app, validAppId);
        getGen(in, m.gen);
    }
    if (!in.ok || in.n != in.end) return false;
    // A record written for another layout is never adopted.
    foreign = fp != fingerprint_;
    return !foreign;
}

RecordStore::Copy RecordStore::readCopy(uint32_t i, Record &out, uint8_t *raw, bool &readError) {
    if (!flash_.read(offset_ + i * kSector, raw, kBytes)) {
        readError = true;
        return Copy::Invalid;
    }
    bool blank = true;
    for (size_t k = 0; k < kBytes && blank; ++k) blank = raw[k] == 0xFF;
    if (blank) return Copy::Blank;
    bool foreign = false;
    if (decode(raw, out, foreign, readError)) return Copy::Valid;
    return foreign ? Copy::Foreign : Copy::Invalid;
}

RecordLoad RecordStore::load(Record &out) {
    writable_ = false;
    active_ = -1;
    activeSeq_ = 0;
    if (sectors_ < 2) return RecordLoad::Corrupt;
    std::unique_ptr<uint8_t[]> best(new (std::nothrow) uint8_t[kBytes]);
    std::unique_ptr<uint8_t[]> raw(new (std::nothrow) uint8_t[kBytes]);
    if (!best || !raw) return RecordLoad::ReadError;
    bool readError = false, any = false, foreign = false, ambiguous = false;
    int pick = -1;
    uint32_t nonBlank = 0, firstNonBlank = 0;
    Record rec;
    for (uint32_t i = 0; i < sectors_; ++i) {
        Copy c = readCopy(i, rec, raw.get(), readError);
        if (c != Copy::Blank) {
            if (!any) firstNonBlank = i;
            any = true;
            ++nonBlank;
        }
        if (c == Copy::Foreign) foreign = true;
        if (c != Copy::Valid) continue;
        if (pick < 0 || rec.seq > out.seq) {
            pick = int(i);
            out = rec;
            ambiguous = false;
            std::memcpy(best.get(), raw.get(), kBytes);
        } else if (rec.seq == out.seq && std::memcmp(best.get(), raw.get(), kBytes) != 0) {
            ambiguous = true;
        }
    }
    if (readError) return RecordLoad::ReadError;
    if (foreign) return RecordLoad::Foreign;
    // Only sector 0 written, and not validly: the very first record write (setup) was cut. No
    // operation can have been recorded before it, so this is still a blank region.
    const bool firstWriteCut = pick < 0 && !foreign && nonBlank == 1 && firstNonBlank == 0;
    if (!any || firstWriteCut) {
        clearRecord(out);
        writable_ = true;
        return RecordLoad::Blank;
    }
    if (pick < 0) return RecordLoad::Corrupt;
    if (ambiguous) return RecordLoad::Ambiguous;
    active_ = pick;
    activeSeq_ = out.seq;
    writable_ = true;
    return RecordLoad::Ok;
}

bool RecordStore::store(Record &rec) {
    if (!writable_ || activeSeq_ >= 0xFFFFFFFEu) return false;
    rec.seq = activeSeq_ + 1;
    const uint32_t target = active_ < 0 ? 0 : (uint32_t(active_) + 1) % sectors_;
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kBytes]);
    std::unique_ptr<uint8_t[]> back(new (std::nothrow) uint8_t[kBytes]);
    if (!buf || !back) return false;
    std::memset(buf.get(), 0xFF, kBytes);
    const size_t n = encode(rec, buf.get());
    if (n == 0) return false;
    const uint32_t addr = offset_ + target * kSector;
    if (!flash_.erase(addr, kSector) || !flash_.program(addr, buf.get(), n)) return false;
    if (!flash_.read(addr, back.get(), kBytes) || std::memcmp(back.get(), buf.get(), kBytes) != 0)
        return false;
    active_ = int(target);
    activeSeq_ = rec.seq;
    return true;
}

} // namespace lc
#endif
