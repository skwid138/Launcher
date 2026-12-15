#if defined(LAUNCHER_LIFECYCLE)
#include "lc_engine.h"
#include <memory>
#include <new>

namespace lc {

namespace {
constexpr uint8_t kMagic = 0xE9;       // ESP image header magic
constexpr uint8_t kHeld = 0xFF;        // magic not yet programmed: the bootloader rejects the image
constexpr size_t kHeaderLen = 16;      // the header bytes a disable zeroes
constexpr size_t kImageHeaderLen = 24; // esp_image_header_t
// Room a copy needs beyond its own size: the sidecar, and the cluster rounding of FAT (clusters
// are at most 64 KiB on the cards this targets).
constexpr uint32_t kSidecarRoom = 0x10000;

uint32_t roundUp(uint32_t v) { return (v + kSector - 1) & ~(kSector - 1); }

std::unique_ptr<uint8_t[]> sectorBuffer() {
    return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[kSector]);
}

// Programs a stream sequentially from `base`, one sector at a time, into erased flash. With
// `holdMagic` the first byte stays 0xFF, so the image isn't bootable until enabled.
class FlashWriter : public ByteSink {
public:
    FlashWriter(Flash &f, uint32_t base, uint32_t limit, bool holdMagic, uint8_t *buf)
        : f_(f), base_(base), limit_(limit), hold_(holdMagic), buf_(buf) {}
    bool put(const uint8_t *d, size_t n) override {
        while (n) {
            size_t take = kSector - fill_;
            if (take > n) take = n;
            std::memcpy(buf_ + fill_, d, take);
            fill_ += take;
            d += take;
            n -= take;
            if (fill_ == kSector && !flush()) return false;
        }
        return true;
    }
    bool flush() {
        if (!fill_) return true;
        if (written_ + fill_ > limit_) return false;
        // With hold_, byte 0 is never programmed: it stays 0xFF until the image is enabled.
        const size_t skip = written_ == 0 && hold_ ? 1 : 0;
        if (fill_ > skip && !f_.program(base_ + written_ + uint32_t(skip), buf_ + skip, fill_ - skip))
            return false;
        written_ += uint32_t(fill_);
        fill_ = 0;
        return true;
    }
    uint32_t written_ = 0;

private:
    Flash &f_;
    uint32_t base_, limit_;
    bool hold_;
    uint8_t *buf_;
    size_t fill_ = 0;
};

class FlashReader : public ByteSource {
public:
    FlashReader(Flash &f, uint32_t base) : f_(f), pos_(base) {}
    bool get(uint8_t *d, size_t n) override {
        if (!f_.read(pos_, d, n)) return false;
        pos_ += uint32_t(n);
        return true;
    }

private:
    Flash &f_;
    uint32_t pos_;
};

// Hashes a stream and keeps its first bytes (the ESP image header).
class HeadHashSink : public ByteSink {
public:
    explicit HeadHashSink(Hasher &h) : h_(h) { h_.begin(); }
    bool put(const uint8_t *d, size_t n) override {
        for (size_t i = 0; i < n && got_ < kImageHeaderLen; ++i) head_[got_++] = d[i];
        h_.update(d, n);
        return true;
    }
    uint8_t head_[kImageHeaderLen] = {};
    size_t got_ = 0;

private:
    Hasher &h_;
};

// Keeps the first sector of a stream.
class FirstSectorSink : public ByteSink {
public:
    explicit FirstSectorSink(uint8_t *buf) : buf_(buf) {}
    bool put(const uint8_t *d, size_t n) override {
        if (got_ < kSector) {
            size_t take = kSector - got_ < n ? kSector - got_ : n;
            std::memcpy(buf_ + got_, d, take);
            got_ += take;
        }
        return true;
    }
    size_t got_ = 0;

private:
    uint8_t *buf_;
};
} // namespace

// Names the managed slots and the record placement, so a record is never read under another
// layout (a changed policy or a moved partition). Its bytes are a persisted format: see the
// golden test before changing anything here.
Digest layoutFingerprint(Hasher &sha, const ManagedLayout &l, bool &ok) {
    uint8_t buf[3 * 28 + 4];
    size_t n = 0;
    const Region *rs[] = {&l.app, &l.data, &l.record};
    for (const Region *r : rs) {
        std::memcpy(buf + n, r->label, 16);
        n += 16;
        buf[n++] = r->type;
        buf[n++] = r->subtype;
        for (int i = 0; i < 4; ++i) buf[n++] = uint8_t(r->offset >> (8 * i));
        for (int i = 0; i < 4; ++i) buf[n++] = uint8_t(r->size >> (8 * i));
        buf[n++] = uint8_t(r->role);
        buf[n++] = 0;
    }
    for (int i = 0; i < 4; ++i) buf[n++] = uint8_t(l.recordSectors >> (8 * i));
    Digest d;
    sha.begin();
    sha.update(buf, n);
    ok = sha.finish(d);
    return d;
}

Engine::Engine(
    Flash &flash, Storage &sd, Hasher &sha, ImageCheck &check, const ManagedLayout &layout, uint32_t session,
    bool afterPowerOn
)
    : flash_(flash, *this), sd_(sd), sha_(sha), check_(check), layout_(layout), session_(session),
      afterPowerOn_(afterPowerOn),
      store_(
          flash_, sha, layout.record.offset, layout.recordSectors,
          layoutFingerprint(sha, layout, fingerprintOk_)
      ),
      lib_(sd, sha) {
    clearRecord(rec_);
}

bool Engine::writable(uint32_t addr, uint32_t len) const {
    // The engine writes only inside the managed slots and its record: a bug can't reach the
    // resident, Launcher or the table. (Firmware that runs later is not constrained by this.)
    const Region *mine[] = {&layout_.app, &layout_.data, &layout_.record};
    for (const Region *r : mine)
        if (addr >= r->offset && len <= r->size && addr - r->offset <= r->size - len) return true;
    return false;
}

RecordLoad Engine::load() {
    state_ = fingerprintOk_ ? store_.load(rec_) : RecordLoad::ReadError;
    return state_;
}

Status Engine::ready() const {
    switch (state_) {
        case RecordLoad::Ok: return Status::Ok;
        case RecordLoad::Blank: return Status::RecordBlank;
        case RecordLoad::Ambiguous: return Status::RecordAmbiguous;
        case RecordLoad::Foreign: return Status::LayoutMismatch;
        default: return Status::RecordCorrupt;
    }
}

// On a failed write the record in memory may be ahead of the one in force: reload it, so no
// decision is ever taken on state that isn't in flash.
bool Engine::commit() {
    if (store_.store(rec_)) return true;
    load();
    return false;
}

const GenRef *Engine::latestOf(const char *app) const {
    for (const LatestMark &m : rec_.marks)
        if (!m.app.empty() && m.app.equals(app)) return &m.gen;
    return nullptr;
}

void Engine::setLatest(const AppId &app, const GenRef &gen) {
    LatestMark *slot = nullptr;
    for (LatestMark &m : rec_.marks)
        if (m.app == app) slot = &m;
    for (LatestMark &m : rec_.marks)
        if (!slot && m.app.empty()) slot = &m;
    // Full: forget an app that is neither the data's owner nor the operation's target. Its latest
    // copy can then only be restored by naming it, never by "latest".
    for (LatestMark &m : rec_.marks)
        if (!slot && m.app != rec_.data.owner && m.app != rec_.op.target) slot = &m;
    if (!slot) return;
    slot->app = app;
    slot->gen = gen;
}

// The owner's barrier is a full power cycle (USB unplugged): what was written in an earlier boot
// is taken as durable only in a boot that began from power-on, which came after those writes.
bool Engine::barrierPassed(uint32_t writtenIn) const { return writtenIn != session_ && afterPowerOn_; }

// Generation numbers come from the record, but a card can hold numbers this record never issued
// (a record restored from an older flash image, a second device sharing the card): start above
// every number already on the card, so no copy is ever written over.
// Returns 0 when no number is left, touching nothing: above a card file numbered ffffffff the
// count wraps to 0 ("no capture"), and issuing ffffffff would wrap the record's counter to 0.
uint32_t Engine::reserveGeneration(const char *app) {
    uint32_t n = rec_.nextGen ? rec_.nextGen : 1;
    uint32_t top = 0;
    if (lib_.highestNumber(app, top) && top >= n) n = top + 1;
    if (n == 0 || n == UINT32_MAX) return 0;
    rec_.nextGen = n + 1;
    return n;
}

// The data owner's latest copy, verified now, holds exactly `live` in the data's current state
// format: no new copy is needed. A copy in another format can hold the same bytes (a release
// that changed its format, on blank data) but can't be restored into this one.
bool Engine::latestHolds(const Digest &live) {
    const GenRef *mark = latestOf(rec_.data.owner.s);
    Generation g;
    return mark && mark->sha == live &&
           lib_.verifyGeneration(rec_.data.owner.s, mark->gen, layout_.data, g) == Status::Ok &&
           g.sha == live && g.format == rec_.data.format;
}

bool Engine::roomForCopy() {
    const int64_t room = sd_.freeBytes();
    return room < 0 || room >= int64_t(layout_.data.size) + kSidecarRoom;
}

bool Engine::needsSave() const {
    return rec_.data.state == DataState::Owned && rec_.op.choice != Choice::Keep;
}

bool Engine::imageHead(uint8_t &head) { return flash_.read(layout_.app.offset, &head, 1); }

// SHA-256 of [addr, addr+len), with its first `headerLen` bytes read as `header` instead.
bool Engine::hashRange(uint32_t addr, uint32_t len, const uint8_t *header, size_t headerLen, Digest &out) {
    auto buf = sectorBuffer();
    if (!buf) return false;
    sha_.begin();
    for (uint32_t done = 0; done < len;) {
        uint32_t n = len - done < kSector ? len - done : kSector;
        if (!flash_.read(addr + done, buf.get(), n)) return false;
        if (done == 0 && header) std::memcpy(buf.get(), header, headerLen < n ? headerLen : n);
        sha_.update(buf.get(), n);
        done += n;
    }
    return sha_.finish(out);
}

bool Engine::slotImageIs(const Digest &image, uint32_t size) {
    Digest d;
    return size && size <= layout_.app.size && hashRange(layout_.app.offset, size, &kMagic, 1, d) &&
           d == image;
}

// As slotImageIs, but tells "not the image" (`same` false) from "couldn't be read or hashed"
// (returns false), which is no evidence either way.
bool Engine::imageIs(const Digest &image, uint32_t size, bool &same) {
    same = false;
    if (!size || size > layout_.app.size) return true;
    Digest d;
    if (!hashRange(layout_.app.offset, size, &kMagic, 1, d)) return false;
    same = d == image;
    return true;
}

bool Engine::eraseRange(uint32_t addr, uint32_t len) { return flash_.erase(addr, roundUp(len)); }

bool Engine::allFF(uint32_t addr, uint32_t len) {
    bool ff = false;
    return readsAllFF(addr, len, ff) && ff;
}

// Whether [addr, addr+len) reads all 0xFF (`ff`); false when it couldn't be read.
bool Engine::readsAllFF(uint32_t addr, uint32_t len, bool &ff) {
    ff = false;
    auto buf = sectorBuffer();
    if (!buf) return false;
    for (uint32_t done = 0; done < len; done += kSector) {
        if (!flash_.read(addr + done, buf.get(), kSector)) return false;
        for (uint32_t i = 0; i < kSector; ++i)
            if (buf[i] != 0xFF) return true;
    }
    ff = true;
    return true;
}

Engine::Gate Engine::classify(const Digest &image, uint32_t size) {
    uint8_t hdr[kHeaderLen];
    if (!flash_.read(layout_.app.offset, hdr, sizeof hdr)) return Gate::Unknown;
    bool zero = true;
    for (uint8_t b : hdr) zero = zero && b == 0;
    if (zero) return Gate::Disabled;
    if (hdr[0] == kHeld) return slotImageIs(image, size) ? Gate::Pending : Gate::Unknown;
    if (hdr[0] == kMagic && slotImageIs(image, size) && check_.bootable(layout_.app.offset, layout_.app.size))
        return Gate::Enabled;
    return Gate::Unknown;
}

// Disable: program the first 16 header bytes to zero (no erase; byte 23, hash_appended, is
// never touched), read back, retry up to three times. Magic, chip id and the hashed header then
// all fail. If the magic still reads 0xE9 the slot could boot: stop before any capture.
Status Engine::disableImage() {
    static const uint8_t zeros[kHeaderLen] = {};
    uint8_t hdr[kHeaderLen];
    for (int attempt = 0; attempt <= 3; ++attempt) {
        if (!flash_.read(layout_.app.offset, hdr, sizeof hdr)) return Status::FlashError;
        if (std::memcmp(hdr, zeros, sizeof hdr) == 0) return Status::Ok;
        if (attempt < 3 && !flash_.program(layout_.app.offset, zeros, sizeof zeros))
            return Status::FlashError;
    }
    // Not all zero after the retries: disabled only if the magic is gone (a marginal cell).
    return hdr[0] == kMagic ? Status::FlashError : Status::Ok;
}

// Enable: program the magic last, then require the full digest and the bootloader's own check;
// otherwise disable again. The caller has verified the held image (Pending) this session.
Status Engine::enableImage(const AppId &app, const Digest &image, uint32_t size) {
    uint8_t head = 0;
    if (!imageHead(head)) return Status::FlashError;
    // Programming only clears bits: a cut while writing 0xE9 over 0xFF leaves a value with every
    // bit of 0xE9 still set, and programming 0xE9 again completes it.
    if ((head & kMagic) != kMagic) return Status::VerifyFailed;
    if (hook_ && !hook_(app.s, hookCtx_)) return Status::PrepareFailed;
    if (head != kMagic && !flash_.program(layout_.app.offset, &kMagic, 1)) return Status::FlashError;
    if (classify(image, size) == Gate::Enabled) return Status::Ok;
    Status s = disableImage();
    return s == Status::Ok ? Status::VerifyFailed : s;
}

Status Engine::checkPackage(const char *app, Manifest &m) {
    if (!sd_.present()) return Status::NoSd;
    Status s = lib_.loadManifest(app, m);
    if (s != Status::Ok) return s;
    if (!admitted(m)) return Status::NotAdmitted;
    if (!dataShapeMatches(m, layout_.data)) return Status::DataShapeMismatch;
    if (m.imageSize > layout_.app.size) return Status::ImageTooLarge;
    HeadHashSink sink(sha_);
    s = lib_.readImage(m, sink);
    if (s != Status::Ok) return s;
    Digest d;
    if (!sha_.finish(d)) return Status::VerifyFailed;
    if (d != m.imageSha || sink.got_ < kImageHeaderLen || sink.head_[0] != kMagic)
        return Status::PackageCorrupt;
    // Before any switch is recorded: an image for another chip or revision would pass the
    // digest and then fail the bootloader's check forever.
    if (!check_.headerOk(sink.head_, kImageHeaderLen)) return Status::ImageIncompatible;
    return Status::Ok;
}

Status Engine::writeImage(Manifest &m) {
    // Check the source before erasing anything, then check what flash holds afterwards.
    AppId app = m.app;
    Status s = checkPackage(app.s, m);
    if (s != Status::Ok) return s;
    if (!eraseRange(layout_.app.offset, m.imageSize)) return Status::FlashError;
    auto buf = sectorBuffer();
    if (!buf) return Status::FlashError;
    FlashWriter w(flash_, layout_.app.offset, layout_.app.size, true, buf.get());
    s = lib_.readImage(m, w);
    if (s != Status::Ok) return s;
    if (!w.flush() || w.written_ != m.imageSize) return Status::FlashError;
    if (classify(m.imageSha, m.imageSize) != Gate::Pending) return Status::VerifyFailed;
    return Status::Ok;
}

// The first sector of `app`'s package, which must still be the image the record names.
Status
Engine::packageFirstSector(const AppId &app, const Digest &image, uint32_t size, uint8_t *buf, uint32_t &n) {
    Manifest m;
    Status s = checkPackage(app.s, m);
    if (s != Status::Ok) return s;
    if (m.imageSha != image || m.imageSize != size) return Status::PackageCorrupt;
    std::memset(buf, 0xFF, kSector);
    FirstSectorSink first(buf);
    s = lib_.readImage(m, first);
    if (s != Status::Ok) return s;
    n = size < kSector ? size : kSector;
    return first.got_ >= n ? Status::Ok : Status::PackageCorrupt;
}

// Re-enable source: a disabled image's first sector is erased and reprogrammed from its package
// (byte 0 stays 0xFF); the image is then Pending.
Status Engine::restoreHeader(const AppId &app, const Digest &image, uint32_t size) {
    auto buf = sectorBuffer();
    if (!buf) return Status::FlashError;
    uint32_t n = 0;
    Status s = packageFirstSector(app, image, size, buf.get(), n);
    if (s != Status::Ok) return s;
    if (!flash_.erase(layout_.app.offset, kSector) ||
        !flash_.program(layout_.app.offset + 1, buf.get() + 1, n - 1))
        return Status::FlashError;
    return classify(image, size) == Gate::Pending ? Status::Ok : Status::VerifyFailed;
}

// Whether the slot still holds `app`'s image as recorded: written (held or enabled), or
// disabled by this engine, completely or by a cut disable. A disable only clears bits, so each
// header byte is then a bit subset of the package's; the header is taken from the package.
Status Engine::slotHolds(const AppId &app, const Digest &image, uint32_t size) {
    if (slotImageIs(image, size)) return Status::Ok;
    uint8_t hdr[kHeaderLen];
    if (!flash_.read(layout_.app.offset, hdr, sizeof hdr)) return Status::FlashError;
    auto buf = sectorBuffer();
    if (!buf) return Status::FlashError;
    uint32_t n = 0;
    Status s = packageFirstSector(app, image, size, buf.get(), n);
    if (s != Status::Ok) return s == Status::NoSd ? s : Status::OwnerUnknown;
    for (size_t i = 0; i < kHeaderLen; ++i)
        if (hdr[i] & ~buf[i]) return Status::OwnerUnknown;
    Digest d;
    if (!hashRange(layout_.app.offset, size, buf.get(), kHeaderLen, d)) return Status::FlashError;
    return d == image ? Status::Ok : Status::OwnerUnknown;
}

// Whether the data the target will boot on is what the owner chose (`asChosen`): the pinned
// copy, a blank partition, or (keep) its own. Checked again right before enabling, which may be
// in a later boot. False when the data couldn't be read or hashed: no evidence of a change.
bool Engine::dataIsAsChosen(bool &asChosen) {
    const Region &d = layout_.data;
    Digest have;
    asChosen = false;
    switch (rec_.op.choice) {
        case Choice::Fresh: return readsAllFF(d.offset, d.size, asChosen);
        case Choice::Restore:
            if (!hashRange(d.offset, d.size, nullptr, 0, have)) return false;
            asChosen = have == rec_.op.restore.sha;
            return true;
        case Choice::Keep:
            asChosen = rec_.data.state == DataState::Owned && rec_.data.owner == rec_.op.target;
            return true;
        default: return true;
    }
}

// ---------------------------------------------------------------- provisioning

Status Engine::adopt(const char *app) {
    if (state_ != RecordLoad::Blank) return state_ == RecordLoad::Ok ? Status::OpPending : ready();
    Manifest m;
    Status s = checkPackage(app, m);
    if (s != Status::Ok) return s;
    if (classify(m.imageSha, m.imageSize) != Gate::Enabled) return Status::ImageNotRecognised;
    clearRecord(rec_);
    rec_.nextGen = 1;
    rec_.slot.state = SlotState::Installed;
    rec_.slot.app = m.app;
    rec_.slot.image = m.imageSha;
    rec_.slot.imageSize = m.imageSize;
    rec_.data.state = DataState::Owned;
    rec_.data.owner = m.app;
    rec_.data.format = m.format;
    if (!commit()) return Status::RecordWriteFailed;
    state_ = RecordLoad::Ok;
    return Status::Ok;
}

Status Engine::discard() {
    if (state_ == RecordLoad::Ok) {
        // Before the barrier the outgoing data may have no verified copy: abort instead.
        if (rec_.op.phase == Phase::Leaving || rec_.op.phase == Phase::Captured)
            return Status::NotAllowedInPhase;
    } else if (state_ != RecordLoad::Blank) {
        return ready();
    }
    // Owned data keeps its owner (lc_engine.h): freeing it here would let the next switch erase
    // it with no capture and no barrier, though it may be the only copy (a stuck Keep switch, a
    // save of this boot, a target that ran in Enabling).
    bool keepData = state_ == RecordLoad::Ok && rec_.data.state == DataState::Owned;
    if (keepData && !rec_.pending() && rec_.slot.state == SlotState::Installed) {
        // A slot that no longer holds the data's owner (written outside the record,
        // skwid138/cardputer-lab#77) leaves nothing to vouch for whose data it is: kept, it would
        // be captured as the owner's newest copy; freed, it may be the owner's only one. Refused,
        // with nothing changed, as save and switch refuse it.
        if (rec_.slot.app != rec_.data.owner) return Status::OwnerUnknown;
        Status h = slotHolds(rec_.slot.app, rec_.slot.image, rec_.slot.imageSize);
        if (h != Status::Ok) return h;
    }
    if (keepData && rec_.pending() && rec_.op.phase == Phase::Enabling && rec_.op.choice != Choice::Keep) {
        // A Fresh or Restore target whose magic was never complete never ran: its data is the
        // switch's own work, freed as from Writing (kept, it would become the target's newest
        // copy at the next switch). Read before the disable below clears the head.
        uint8_t head = 0;
        if (!imageHead(head)) return Status::FlashError;
        if ((head & kMagic) == kMagic && head != kMagic) keepData = false;
    }
    Status s = disableImage();
    if (s != Status::Ok) return s;
    if (state_ == RecordLoad::Blank) {
        clearRecord(rec_);
        rec_.nextGen = 1;
    }
    // The slot becomes free; saved copies and their latest marks stay.
    std::memset(&rec_.op, 0, sizeof rec_.op);
    std::memset(&rec_.slot, 0, sizeof rec_.slot);
    if (!keepData) std::memset(&rec_.data, 0, sizeof rec_.data);
    if (!commit()) return Status::RecordWriteFailed;
    state_ = RecordLoad::Ok;
    return Status::Ok;
}

// ---------------------------------------------------------------- save

Status Engine::save(uint32_t &gen) {
    gen = 0;
    Status s = ready();
    if (s != Status::Ok) return s;
    if (rec_.pending()) return Status::OpPending;
    if (rec_.data.state != DataState::Owned || rec_.slot.state != SlotState::Installed ||
        rec_.slot.app != rec_.data.owner)
        return Status::OwnerUnknown;
    if (!sd_.present()) return Status::NoSd;
    // The slot must still hold the recorded app, or its data may be someone else's
    // (skwid138/cardputer-lab#77).
    s = slotHolds(rec_.slot.app, rec_.slot.image, rec_.slot.imageSize);
    if (s != Status::Ok) return s;
    Digest live;
    if (!hashRange(layout_.data.offset, layout_.data.size, nullptr, 0, live)) return Status::FlashError;
    if (latestHolds(live)) {
        gen = latestOf(rec_.data.owner.s)->gen;
        return Status::Ok;
    }
    if (!roomForCopy()) return Status::SdFull;
    const uint32_t n = reserveGeneration(rec_.data.owner.s);
    if (!n) return Status::GenerationsExhausted;
    if (!commit()) return Status::RecordWriteFailed;
    FlashReader src(flash_, layout_.data.offset);
    s = lib_.writeGeneration(rec_.data.owner.s, n, rec_.data.format, layout_.data, src, live, session_);
    if (s != Status::Ok) return s;
    setLatest(rec_.data.owner, GenRef{n, live});
    if (!commit()) return Status::RecordWriteFailed;
    gen = n;
    return Status::Ok;
}

// ---------------------------------------------------------------- switching

Status Engine::beginSwitch(const Request &req) {
    Status s = ready();
    if (s != Status::Ok) return s;
    if (rec_.pending()) return Status::OpPending;
    if (rec_.slot.state == SlotState::InFlux || rec_.data.state == DataState::InFlux)
        return Status::RecordCorrupt;
    Manifest m;
    s = checkPackage(req.app, m);
    if (s != Status::Ok) return s;
    // The slot must still hold what the record says, or nothing about its data can be trusted.
    if (rec_.slot.state == SlotState::Installed) {
        s = slotHolds(rec_.slot.app, rec_.slot.image, rec_.slot.imageSize);
        if (s != Status::Ok) return s;
    }

    GenRef restore = {};
    switch (req.choice) {
        case Choice::Keep:
            if (rec_.data.state != DataState::Owned || !rec_.data.owner.equals(req.app))
                return Status::NotOwnData;
            if (rec_.data.format != m.format) return Status::StateIncompatible;
            break;
        case Choice::Restore: {
            // "Latest" is the record's mark, never whatever copy the card still verifies: a lost
            // newest copy is refused, not silently replaced by an older one.
            const GenRef *mark = latestOf(req.app);
            if (!req.gen && !mark) return Status::NoGeneration;
            Generation g;
            s = lib_.verifyGeneration(req.app, req.gen ? req.gen : mark->gen, layout_.data, g);
            if (s != Status::Ok) return s;
            if (!req.gen && g.sha != mark->sha) return Status::GenerationCorrupt;
            if (g.format != m.format) return Status::StateIncompatible;
            restore.gen = g.gen;
            restore.sha = g.sha;
            break;
        }
        case Choice::Fresh: break;
        default: return Status::BadRequest;
    }

    GenRef capture = {};
    if (rec_.data.state == DataState::Owned && req.choice != Choice::Keep) {
        // An existing verified copy of the live data spares a new capture; leaving() checks it
        // again, and its write session decides whether the barrier still has to pass.
        Digest live;
        if (!hashRange(layout_.data.offset, layout_.data.size, nullptr, 0, live)) return Status::FlashError;
        if (latestHolds(live)) {
            capture = *latestOf(rec_.data.owner.s);
        } else if (!roomForCopy()) {
            return Status::SdFull;
        }
    }

    rec_.op.phase = Phase::Leaving;
    rec_.op.choice = req.choice;
    rec_.op.target = m.app;
    rec_.op.targetImage = m.imageSha;
    rec_.op.targetImageSize = m.imageSize;
    rec_.op.targetFormat = m.format;
    if (rec_.slot.state == SlotState::Installed) {
        rec_.op.outgoing = rec_.slot.app;
        rec_.op.outgoingImage = rec_.slot.image;
        rec_.op.outgoingImageSize = rec_.slot.imageSize;
    }
    rec_.op.capture = capture;
    rec_.op.captureSession = 0;
    rec_.op.restore = restore;
    if (!commit()) return Status::RecordWriteFailed;
    return advance();
}

Status Engine::resume() {
    Status s = ready();
    if (s != Status::Ok) return s;
    if (!rec_.pending()) return Status::NoOpPending;
    return advance();
}

Status Engine::advance() {
    for (int steps = 0;; ++steps) {
        if (steps >= kMaxPhaseSteps) return Status::NoProgress;
        Status s;
        switch (rec_.op.phase) {
            case Phase::None: return Status::Ok;
            case Phase::Leaving: s = leaving(); break;
            case Phase::Captured: s = captured(); break;
            case Phase::Writing: s = writing(); break;
            case Phase::Enabling: s = enabling(); break;
            default: return Status::RecordCorrupt;
        }
        if (s != Status::Ok) return s;
    }
}

Status Engine::leaving() {
    Status s = disableImage();
    if (s != Status::Ok) return s;
    if (!needsSave()) return toWriting();

    Digest live;
    if (!hashRange(layout_.data.offset, layout_.data.size, nullptr, 0, live)) return Status::FlashError;
    if (rec_.op.capture.gen) {
        Generation g;
        if (lib_.verifyGeneration(rec_.data.owner.s, rec_.op.capture.gen, layout_.data, g) == Status::Ok &&
            g.sha == live && g.format == rec_.data.format) {
            rec_.op.capture.sha = live;
            setLatest(rec_.data.owner, rec_.op.capture);
            // Written before the power cycle this boot began with, read back intact now: the
            // barrier has passed.
            if (barrierPassed(g.session)) return toWriting();
            rec_.op.captureSession = session_;
            rec_.op.phase = Phase::Captured;
            return commit() ? Status::NeedsReboot : Status::RecordWriteFailed;
        }
    }
    if (!sd_.present()) return Status::NoSd;
    if (!roomForCopy()) return Status::SdFull;
    // A fresh generation number for every attempt: a number once used is never rewritten.
    const uint32_t n = reserveGeneration(rec_.data.owner.s);
    if (!n) return Status::GenerationsExhausted;
    rec_.op.capture.gen = n;
    rec_.op.capture.sha = live;
    if (!commit()) return Status::RecordWriteFailed;
    FlashReader src(flash_, layout_.data.offset);
    s = lib_.writeGeneration(
        rec_.data.owner.s, rec_.op.capture.gen, rec_.data.format, layout_.data, src, live, session_
    );
    if (s != Status::Ok) return s == Status::NoSd ? s : Status::CaptureFailed;
    setLatest(rec_.data.owner, rec_.op.capture);
    rec_.op.captureSession = session_;
    rec_.op.phase = Phase::Captured;
    return commit() ? Status::NeedsReboot : Status::RecordWriteFailed;
}

Status Engine::captured() {
    // An interrupted abort can leave the outgoing image enabled under this phase: disable it
    // again before anything else, so it can't run while its copy is checked or its data replaced.
    Status s = disableImage();
    if (s != Status::Ok) return s;
    if (!barrierPassed(rec_.op.captureSession)) return Status::NeedsReboot;
    Digest live;
    if (!hashRange(layout_.data.offset, layout_.data.size, nullptr, 0, live)) return Status::FlashError;
    Generation g;
    s = lib_.verifyGeneration(rec_.data.owner.s, rec_.op.capture.gen, layout_.data, g);
    if (s == Status::NoSd) return s;
    if (s == Status::Ok && g.sha == rec_.op.capture.sha && live == rec_.op.capture.sha) return toWriting();
    // The copy didn't survive the power cycle, or the source changed (the outgoing app ran after an
    // interrupted abort): capture again, under a new number.
    rec_.op.phase = Phase::Leaving;
    rec_.op.capture.gen = 0;
    return commit() ? Status::Ok : Status::RecordWriteFailed;
}

Status Engine::toWriting() {
    Status s = disableImage();
    if (s != Status::Ok) return s;
    rec_.slot.state = SlotState::InFlux;
    rec_.slot.app = rec_.op.target;
    if (rec_.op.choice != Choice::Keep) {
        rec_.data.state = DataState::InFlux;
        rec_.data.owner = rec_.op.target;
        rec_.data.format = rec_.op.targetFormat;
    }
    rec_.op.phase = Phase::Writing;
    return commit() ? Status::Ok : Status::RecordWriteFailed;
}

Status Engine::writing() {
    // Judge the slot by the recorded digest first: a held image already written needs no
    // package (the card may have lost it since).
    if (classify(rec_.op.targetImage, rec_.op.targetImageSize) != Gate::Pending) {
        // Whatever the slot holds must not be bootable while it is rewritten, and a software
        // reset during the slow package check below would boot it: disable before anything.
        Status s = disableImage();
        if (s != Status::Ok) return s;
        Manifest m;
        s = lib_.loadManifest(rec_.op.target.s, m);
        if (s != Status::Ok) return s;
        // The package may have changed on the card since the operation began.
        if (m.imageSha != rec_.op.targetImage || m.imageSize != rec_.op.targetImageSize ||
            m.format != rec_.op.targetFormat)
            return Status::PackageCorrupt;
        s = writeImage(m);
        if (s != Status::Ok) return s;
    }

    const Region &d = layout_.data;
    switch (rec_.op.choice) {
        case Choice::Keep:
            if (rec_.data.state != DataState::Owned || rec_.data.owner != rec_.op.target)
                return Status::NotOwnData;
            break;
        case Choice::Fresh:
            if (!allFF(d.offset, d.size)) {
                if (!eraseRange(d.offset, d.size)) return Status::FlashError;
                if (!allFF(d.offset, d.size)) return Status::VerifyFailed;
            }
            break;
        case Choice::Restore: {
            Digest have;
            if (!hashRange(d.offset, d.size, nullptr, 0, have)) return Status::FlashError;
            if (have != rec_.op.restore.sha) {
                // Verify the source before erasing; then verify what flash holds.
                Generation g;
                Status s = lib_.verifyGeneration(rec_.op.target.s, rec_.op.restore.gen, d, g);
                if (s != Status::Ok) return s;
                if (g.sha != rec_.op.restore.sha) return Status::GenerationCorrupt;
                if (!eraseRange(d.offset, d.size)) return Status::FlashError;
                auto buf = sectorBuffer();
                if (!buf) return Status::FlashError;
                FlashWriter w(flash_, d.offset, d.size, false, buf.get());
                uint32_t size = 0;
                s = lib_.readGeneration(rec_.op.target.s, rec_.op.restore.gen, w, size);
                // A card pulled mid-copy is a missing card, not a damaged copy.
                if (s != Status::Ok) return sd_.present() ? s : Status::NoSd;
                if (!w.flush() || size != d.size) return sd_.present() ? Status::FlashError : Status::NoSd;
                if (!hashRange(d.offset, d.size, nullptr, 0, have) || have != rec_.op.restore.sha)
                    return Status::VerifyFailed;
            }
            break;
        }
        default: return Status::RecordCorrupt;
    }

    rec_.slot.state = SlotState::Installed;
    rec_.slot.app = rec_.op.target;
    rec_.slot.image = rec_.op.targetImage;
    rec_.slot.imageSize = rec_.op.targetImageSize;
    rec_.data.state = DataState::Owned;
    rec_.data.owner = rec_.op.target;
    rec_.data.format = rec_.op.targetFormat;
    rec_.op.phase = Phase::Enabling;
    return commit() ? Status::Ok : Status::RecordWriteFailed;
}

Status Engine::enabling() {
    if (classify(rec_.op.targetImage, rec_.op.targetImageSize) == Gate::Enabled) return finish();
    uint8_t head = 0;
    if (!imageHead(head)) return Status::FlashError;
    bool same = false, asChosen = false;
    // A failed read or hash shows nothing: change nothing.
    if (!imageIs(rec_.op.targetImage, rec_.op.targetImageSize, same) || !dataIsAsChosen(asChosen))
        return Status::FlashError;
    // The magic has never been complete only while the first byte reads 0xFF or a torn enable
    // over it (every bit of 0xE9 still set, and more: programming only clears bits). Anything
    // else is 0xE9 or a disable that cleared bits of it: a software reset may have started the
    // target, which then writes its own data. A Keep step never writes the data, so it goes on
    // as before; a Fresh or Restore step is never redone over data the target may have written.
    const bool neverEnabled = (head & kMagic) == kMagic && head != kMagic;
    if (!neverEnabled && rec_.op.choice != Choice::Keep) {
        if (head == kMagic && same && check_.bootable(layout_.app.offset, layout_.app.size)) return finish();
        if (!asChosen) return keepTargetsData(head, same);
        // The data still reads exactly as chosen: whatever ran left it so, the data step writes
        // nothing, and the image may be rewritten as below.
    } else if (!asChosen) {
        // The data changed since Writing verified it (this can be a later boot), and the target
        // has not run on it: it is written again. An image whose magic was never complete can't
        // start, and writing() disables anything not held, so the record goes first: disabling
        // first would leave a cleared head under Enabling at a cut, which reads as "may have
        // run". A Keep target's magic may be complete: it is disabled first.
        if (!neverEnabled) {
            Status d = disableImage();
            if (d != Status::Ok) return d;
        }
        rec_.op.phase = Phase::Writing;
        rec_.slot.state = SlotState::InFlux;
        if (rec_.op.choice != Choice::Keep) rec_.data.state = DataState::InFlux;
        return commit() ? Status::Ok : Status::RecordWriteFailed;
    }
    Status s = Status::VerifyFailed;
    // Enabling needs the held image verified now (Pending, or a torn enable over it).
    const bool held = (head & kMagic) == kMagic && same;
    if (held) s = enableImage(rec_.op.target, rec_.op.targetImage, rec_.op.targetImageSize);
    if (s == Status::PrepareFailed) return s; // still held and verified: retry later
    if (s == Status::Ok) return finish();
    // Not bootable as recorded: disable, and rewrite it from the package. A held image that
    // verified but failed the bootloader's check stops here for the owner to see. If enableImage
    // set the magic, it disabled the image again in this same call: a reset in between would
    // have ended the call before this record write, so the target has not run.
    Status d = disableImage();
    if (d != Status::Ok) return d;
    rec_.op.phase = Phase::Writing;
    rec_.slot.state = SlotState::InFlux;
    // Writing may erase or rewrite a Fresh or Restore switch's data, so it is the switch's own
    // work again, not the target's state: it read exactly as chosen above, and the image is
    // disabled. Freeing the slot then frees it, as from any Writing (never a torn copy kept and
    // later captured as the target's newest).
    if (rec_.op.choice != Choice::Keep) rec_.data.state = DataState::InFlux;
    if (!commit()) return Status::RecordWriteFailed;
    return held ? s : Status::Ok;
}

// A Fresh or Restore target whose magic is or was complete, over data that no longer reads as
// chosen (enabling()): the target may have written it. Stop with the data as it is, never back
// to Writing, which would erase (Fresh) or roll back (Restore) it. An image other than the
// verified target that carries the magic is disabled so it can't start; the verified target is
// left as it is (a later Resume checks it again).
Status Engine::keepTargetsData(uint8_t head, bool same) {
    if (head == kMagic && !same) {
        Status d = disableImage();
        if (d != Status::Ok) return d;
    }
    return Status::TargetMayHaveRun;
}

Status Engine::finish() {
    std::memset(&rec_.op, 0, sizeof rec_.op); // operation done; ownership and marks stay
    return commit() ? Status::Ok : Status::RecordWriteFailed;
}

// ---------------------------------------------------------------- recovery

Status Engine::abort() {
    Status s = ready();
    if (s != Status::Ok) return s;
    if (!rec_.pending()) return Status::NoOpPending;
    if (rec_.op.phase != Phase::Leaving && rec_.op.phase != Phase::Captured) return Status::NotAllowedInPhase;
    if (!rec_.op.outgoing.empty()) {
        const Digest &img = rec_.op.outgoingImage;
        const uint32_t len = rec_.op.outgoingImageSize;
        // The record (Leaving or Captured) still names the outgoing app as its data's owner, and
        // nothing has written that data: re-enabling under it is safe.
        if (classify(img, len) != Gate::Enabled) {
            if (classify(img, len) != Gate::Pending) {
                s = disableImage();
                if (s != Status::Ok) return s;
                s = restoreHeader(rec_.op.outgoing, img, len);
                if (s == Status::NoSd || s == Status::PackageMissing || s == Status::PackageCorrupt ||
                    s == Status::ManifestInvalid || s == Status::NotAdmitted ||
                    s == Status::ImageIncompatible)
                    return Status::OutgoingPackageUnavailable;
                if (s != Status::Ok) return s;
            }
            s = enableImage(rec_.op.outgoing, img, len);
            if (s != Status::Ok) return s;
        }
    }
    std::memset(&rec_.op, 0, sizeof rec_.op); // operation done; ownership and marks stay
    return commit() ? Status::Ok : Status::RecordWriteFailed;
}

Status Engine::recover(Choice choice, uint32_t gen) {
    Status s = ready();
    if (s != Status::Ok) return s;
    if (!rec_.pending()) return Status::NoOpPending;
    if (rec_.op.phase != Phase::Writing) return Status::NotAllowedInPhase;
    // A Keep switch never captured its data: it is the app's live and only state.
    if (rec_.op.choice == Choice::Keep) return Status::DataNotSaved;
    if (choice == Choice::Fresh) {
        rec_.op.choice = Choice::Fresh;
        rec_.op.restore = GenRef{};
    } else if (choice == Choice::Restore && gen) {
        Generation g;
        s = lib_.verifyGeneration(rec_.op.target.s, gen, layout_.data, g);
        if (s != Status::Ok) return s;
        if (g.format != rec_.op.targetFormat) return Status::StateIncompatible;
        rec_.op.choice = Choice::Restore;
        rec_.op.restore.gen = g.gen;
        rec_.op.restore.sha = g.sha;
    } else {
        return Status::BadRequest;
    }
    rec_.data.state = DataState::InFlux;
    rec_.data.owner = rec_.op.target;
    rec_.data.format = rec_.op.targetFormat;
    if (!commit()) return Status::RecordWriteFailed;
    return advance();
}

Status Engine::planPrune(const char *app, size_t keep, PrunePlan &plan) {
    plan.items.clear();
    if (keep == 0 || !plan.app.set(app)) return Status::BadRequest;
    Status s = ready();
    if (s != Status::Ok) return s;
    if (rec_.pending()) return Status::OpPending;
    if (!sd_.present()) return Status::NoSd;
    std::vector<uint32_t> gens;
    if (!lib_.listGenerations(app, gens)) return Status::NoGeneration;
    size_t kept = 0;
    const GenRef *mark = latestOf(app);
    for (size_t i = gens.size(); i-- > 0;) {
        Generation g;
        if (lib_.verifyGeneration(app, gens[i], layout_.data, g) != Status::Ok) continue;
        if (mark && mark->gen == gens[i]) { // the latest kept state is never pruned
            ++kept;
            continue;
        }
        if (kept < keep) {
            ++kept;
            continue;
        }
        plan.items.insert(plan.items.begin(), PruneItem{g.gen, g.size, g.sha, false, PruneResult::NotTried});
    }
    // Files of failed attempts (a copy whose sidecar was never written) are never generations.
    std::vector<uint32_t> loose;
    if (!lib_.unfinishedCopies(app, loose)) return sd_.present() ? Status::CaptureFailed : Status::NoSd;
    for (uint32_t n : loose) {
        if (mark && mark->gen == n) continue; // the latest kept state's file, its sidecar lost: kept
        uint32_t size = 0;
        if (!lib_.copySize(app, n, size)) continue; // unreadable: left alone, never offered blind
        plan.items.push_back(PruneItem{n, size, Digest{}, true, PruneResult::NotTried});
    }
    return Status::Ok;
}

// Removes one confirmed item if it is still what the owner was shown. What is on the card comes
// only from complete directory listings, never from remove()'s return or exists(): on the device
// exists() reads an I/O error as "absent", and present() stays true after the card is pulled.
PruneResult Engine::removeItem(const char *app, const PruneItem &item) {
    const GenRef *mark = latestOf(app);
    if (mark && mark->gen == item.gen) return PruneResult::Changed;
    bool side = false, copy = false;
    if (!lib_.filesOnCard(app, item.gen, side, copy)) return PruneResult::NotTried;
    if (!side && !copy) return PruneResult::Removed; // already gone
    if (item.unfinished) {
        if (side) return PruneResult::Changed;
    } else {
        if (!side) return PruneResult::Changed; // only its copy file is left: offered again as unfinished
        Generation g;
        const Status s = lib_.readSidecar(app, item.gen, layout_.data, g);
        // A sidecar that was read and names other content is a change. A read or parse failure may
        // be the card failing: stop rather than go on.
        if (s == Status::StateIncompatible || (s == Status::Ok && g.sha != item.sha))
            return PruneResult::Changed;
        if (s != Status::Ok) return PruneResult::NotTried;
    }
    bool sidecarGone = false;
    const bool gone = lib_.removeGeneration(app, item.gen, &sidecarGone);
    if (!lib_.filesOnCard(app, item.gen, side, copy)) return PruneResult::Unknown;
    if (side) return PruneResult::Failed;
    // "File left" only when the sidecar's removal was reported done and then seen done: a removal
    // the card reported failed can't be taken as done because a listing no longer shows the file.
    if (copy) {
        if (item.unfinished) return PruneResult::Failed;
        return sidecarGone ? PruneResult::FileLeft : PruneResult::Unknown;
    }
    return gone ? PruneResult::Removed : PruneResult::Unknown;
}

// Removing old copies is off. The planning below protects only this record's latest marks and
// counts copies by number, but the card can hold copies this record never made or no longer
// tracks: another managed unit's (whose only or latest copy one may be), an older lineage's (a
// record restored from an older flash image), copies whose mark this record dropped (more apps
// than marks), copies whose sidecar is gone, and copies of this boot that haven't passed the
// barrier. Sidecar schema 1 carries no record identity, so none of these can be told apart
// without a new on-disk format, and a copy whose owner is unknown is never removed. Nothing is
// read or asked: the menu shows the reason.
//
// To re-enable (an owner decision, then its own review): give the record and every new sidecar a
// record identity (a persisted format change); plan only copies carrying this record's identity,
// never legacy copies without one, never copies written in this boot or before the last barrier,
// and keep each app's newest verified copy even when its mark was dropped; then call
// pruneUnchecked() with that filter and run its tests (test_lifecycle_prune.inc and the prune
// searches in test_lifecycle_faults.inc) against the new planning.
Status Engine::prune(
    const std::vector<AppId> &, size_t, PruneAsk ask, void *, std::vector<PrunePlan> &plans
) {
    plans.clear();
    return ask ? Status::PruneUnavailable : Status::BadRequest;
}

Status Engine::pruneUnchecked(
    const std::vector<AppId> &apps, size_t keep, PruneAsk ask, void *ctx, std::vector<PrunePlan> &plans
) {
    plans.clear();
    if (!ask) return Status::BadRequest;
    for (const AppId &app : apps) {
        PrunePlan p;
        Status s = planPrune(app.s, keep, p);
        if (s == Status::NoGeneration) continue; // nothing saved for this app
        if (s != Status::Ok) {
            plans.clear(); // nobody was asked about any of them
            return s;
        }
        if (!p.items.empty()) plans.push_back(p);
    }
    if (plans.empty()) return Status::Ok;
    if (!ask(plans, ctx)) return Status::Declined;
    // The answer came from the owner, not this engine: check again before removing anything.
    Status s = ready();
    if (s != Status::Ok) return s;
    if (rec_.pending()) return Status::OpPending;
    bool stopped = false, incomplete = false;
    for (PrunePlan &p : plans) {
        for (PruneItem &item : p.items) {
            if (stopped || !sd_.present()) {
                incomplete = stopped = true;
                continue; // stays NotTried
            }
            item.result = removeItem(p.app.s, item);
            if (item.result == PruneResult::Removed) continue;
            incomplete = true;
            // A failing card stops here; a copy that changed is only left alone.
            if (item.result != PruneResult::Changed) stopped = true;
        }
    }
    if (!incomplete) return Status::Ok;
    return sd_.present() ? Status::PruneIncomplete : Status::NoSd;
}

bool Engine::launchAllowed() {
    if (state_ != RecordLoad::Ok || rec_.pending()) return false;
    if (rec_.slot.state != SlotState::Installed || rec_.data.state != DataState::Owned) return false;
    if (rec_.slot.app != rec_.data.owner) return false;
    return classify(rec_.slot.image, rec_.slot.imageSize) == Gate::Enabled;
}

const char *statusText(Status s) {
    switch (s) {
        case Status::Ok: return "Done";
        // A quick off and on can give the chip a power-on reset while the card, with its own
        // capacitance and reset level, keeps power. The wait is an estimate meant to cover that,
        // not a measured figure.
        case Status::NeedsReboot: return "Power off, unplug USB, wait 10 seconds, power on";
        case Status::LayoutMismatch: return "Layout mismatch";
        case Status::RecordBlank: return "Not set up";
        case Status::RecordCorrupt: return "Record corrupt";
        case Status::RecordAmbiguous: return "Record ambiguous";
        case Status::OpPending: return "Operation pending";
        case Status::NoOpPending: return "Nothing pending";
        case Status::NoSd: return "No SD card";
        case Status::PackageMissing: return "Package missing";
        case Status::ManifestInvalid: return "Manifest invalid";
        case Status::NotAdmitted: return "Not admitted";
        case Status::ImageTooLarge: return "Image too large";
        case Status::ImageIncompatible: return "Image not for this device";
        case Status::DataShapeMismatch: return "Data shape mismatch";
        case Status::PackageCorrupt: return "Package corrupt";
        case Status::OwnerUnknown: return "Owner unknown";
        case Status::NotOwnData: return "Not its own data";
        case Status::NoGeneration: return "No saved state";
        case Status::GenerationCorrupt: return "Saved state corrupt";
        case Status::StateIncompatible: return "State incompatible";
        case Status::SdFull: return "SD card full";
        case Status::GenerationsExhausted: return "Saved-state numbers used up";
        case Status::NotAllowedInPhase: return "Not allowed now";
        case Status::BadRequest: return "Bad request";
        case Status::ImageNotRecognised: return "Image not recognised";
        case Status::CaptureFailed: return "Save failed";
        case Status::FlashError: return "Flash error";
        case Status::VerifyFailed: return "Verify failed";
        case Status::RecordWriteFailed: return "Record write failed";
        case Status::OutgoingPackageUnavailable: return "Outgoing package missing";
        case Status::PrepareFailed: return "Launcher state update failed";
        case Status::NoProgress: return "Stopped: no progress";
        case Status::TargetMayHaveRun: return "Target may have run: data kept, free the slot";
        case Status::DataNotSaved: return "Data not saved: free the slot, then switch";
        case Status::Declined: return "Nothing removed";
        case Status::PruneIncomplete: return "Some copies remain";
        case Status::PruneUnavailable: return "Nothing removed: copies may be another device's";
    }
    return "?";
}

} // namespace lc
#endif
