// Managed fixed-slot lifecycle: the ownership and interruption record.
//
// A ring of K 4 KiB sectors at the start of a dedicated flash region (K = 2 is an A/B pair).
// Each copy carries a sequence number, the managed layout's fingerprint and a SHA-256 over its
// bytes; the valid copy with the highest sequence wins. A write erases the next sector of the
// ring, programs it and reads it back (the flash driver doesn't verify writes), so a power cut
// during a write leaves the previous record in force. Two valid copies with the same sequence
// but different contents are ambiguous, a region with no valid copy that isn't blank is corrupt,
// and a valid copy written for another layout is foreign: all three refuse every managed
// operation. Limits: solid faults only. A copy that verifies after its write but later decays (a
// marginal cell, outside the fault model) lets an older copy win: one write back with K = 2, up
// to K - 1 with a longer ring.
//
// Wear: one sector erase per record write, round robin: a switch writes the record about six
// times, so K = 2 erases each sector three times per switch and K = 8 about 0.75 times.
#ifndef LAUNCHER_LC_RECORD_H
#define LAUNCHER_LC_RECORD_H

#include "lc_ports.h"

namespace lc {

enum class SlotState : uint8_t { Empty = 0, Installed = 1, InFlux = 2 };
enum class DataState : uint8_t { Empty = 0, Owned = 1, InFlux = 2 };
enum class Phase : uint8_t { None = 0, Leaving = 1, Captured = 2, Writing = 3, Enabling = 4 };
enum class Choice : uint8_t { None = 0, Restore = 1, Fresh = 2, Keep = 3 };

// A saved data generation: its number (reserved in the record, never reused) and content hash.
struct GenRef {
    uint32_t gen;
    Digest sha;
};

// The generation holding an app's latest kept state. "Restore the latest copy" means exactly this
// one: if it is missing or changed, the restore is refused rather than falling back to an older
// copy the card still has. An older copy is used only when the owner names it.
struct LatestMark {
    AppId app; // "" for an unused entry
    GenRef gen;
};
constexpr size_t kMarks = 8;

struct Record {
    uint32_t seq;
    uint32_t nextGen;
    struct {
        SlotState state;
        AppId app;
        Digest image;
        uint32_t imageSize;
    } slot; // the managed app slot
    struct {
        DataState state;
        AppId owner;
        Format format;
    } data; // the managed data slot
    struct {
        Phase phase; // Phase::None: no operation pending
        Choice choice;
        AppId target;
        Digest targetImage;
        uint32_t targetImageSize;
        Format targetFormat;
        AppId outgoing; // the app the slot held when the operation began ("" if none)
        Digest outgoingImage;
        uint32_t outgoingImageSize;
        GenRef capture;          // the verified copy of the outgoing owner's data (gen 0: none needed)
        uint32_t captureSession; // the boot session the capture was written or verified in
        GenRef restore;          // the generation to restore (Choice::Restore)
    } op;
    LatestMark marks[kMarks];

    bool pending() const { return op.phase != Phase::None; }
};

void clearRecord(Record &r);

enum class RecordLoad : uint8_t { Ok, Blank, Corrupt, Ambiguous, Foreign, ReadError };

class RecordStore {
public:
    static constexpr size_t kBytes = 2048; // encoded size budget per copy (half a sector)
    // `sectors` (K >= 2) ring sectors from `offset`; `fingerprint` names the managed layout.
    RecordStore(Flash &flash, Hasher &sha, uint32_t offset, uint32_t sectors, const Digest &fingerprint)
        : flash_(flash), sha_(sha), offset_(offset), sectors_(sectors), fingerprint_(fingerprint) {}
    RecordLoad load(Record &out);
    // Writes `rec` with the next sequence number to the next ring sector and verifies it. Only
    // after a load() that returned Ok or Blank; never over a corrupt, ambiguous or foreign region.
    bool store(Record &rec);

private:
    enum class Copy : uint8_t { Blank, Valid, Invalid, Foreign };
    Copy readCopy(uint32_t i, Record &out, uint8_t *raw, bool &readError);
    size_t encode(const Record &r, uint8_t *out);
    bool decode(const uint8_t *raw, Record &out, bool &foreign, bool &hashError);
    Flash &flash_;
    Hasher &sha_;
    uint32_t offset_;
    uint32_t sectors_;
    Digest fingerprint_;
    int active_ = -1; // ring sector holding the record in force; -1 when blank
    uint32_t activeSeq_ = 0;
    bool writable_ = false;
};

} // namespace lc

#endif
