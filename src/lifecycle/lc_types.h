// Managed fixed-slot lifecycle: shared types.
//
// The lifecycle module lets the owner switch the firmware in one managed app slot while each
// firmware's data-partition state is saved to and restored from the SD card. Ownership and the
// interruption record live in a dedicated flash region, never in NVS. The module is a set of
// safeguards for the owner's own workflow, not security isolation: any firmware that runs still
// has full access to the flash.
#ifndef LAUNCHER_LC_TYPES_H
#define LAUNCHER_LC_TYPES_H

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace lc {

constexpr size_t kIdMax = 48;     // stable application id
constexpr size_t kFormatMax = 32; // state format token
constexpr size_t kPathMax = 128;
constexpr uint32_t kSector = 0x1000;

struct Digest {
    uint8_t b[32];
    bool operator==(const Digest &o) const { return std::memcmp(b, o.b, sizeof b) == 0; }
    bool operator!=(const Digest &o) const { return !(*this == o); }
};

// Bounded, NUL-terminated text (ids and format tokens); an empty string means "none".
template <size_t N> struct Text {
    char s[N + 1];
    bool empty() const { return s[0] == '\0'; }
    bool equals(const char *o) const { return o && std::strncmp(s, o, N + 1) == 0; }
    bool operator==(const Text &o) const { return std::strncmp(s, o.s, N + 1) == 0; }
    bool operator!=(const Text &o) const { return !(*this == o); }
    bool set(const char *v) {
        if (!v || std::strlen(v) > N) return false;
        std::memset(s, 0, sizeof s);
        std::memcpy(s, v, std::strlen(v));
        return true;
    }
};
using AppId = Text<kIdMax>;
using Format = Text<kFormatMax>;

// App ids: 1..48 of [a-z0-9._-], starting with [a-z0-9] and not ending with '.':
// [a-z0-9]([a-z0-9._-]{0,46}[a-z0-9_-])?  (a dot is never last: FAT drops trailing dots)
bool validAppId(const char *id);
// Format tokens: 1..32 of [A-Za-z0-9._+-].
bool validFormat(const char *f);

enum class Status : uint8_t {
    Ok,
    NeedsReboot, // the durability barrier: a power cycle (off with USB unplugged, then on), then resume
    // Refusals before any write
    LayoutMismatch,
    RecordBlank,
    RecordCorrupt,
    RecordAmbiguous,
    OpPending,
    NoOpPending,
    NoSd,
    PackageMissing,
    ManifestInvalid,
    NotAdmitted,
    ImageTooLarge,
    ImageIncompatible, // the image header names another chip or revision range
    DataShapeMismatch,
    PackageCorrupt,
    OwnerUnknown,
    NotOwnData,
    NoGeneration,
    GenerationCorrupt,
    StateIncompatible,
    SdFull,
    GenerationsExhausted, // no number left: the card holds fffffffe or ffffffff, or the counter is at its top
    NotAllowedInPhase,
    BadRequest,
    ImageNotRecognised,
    // Failures during an operation (the operation stays recorded for recovery)
    CaptureFailed,
    FlashError,
    VerifyFailed,
    RecordWriteFailed,
    OutgoingPackageUnavailable,
    PrepareFailed, // the pre-enable hook (Launcher's own state) failed; the image stays held
    NoProgress,    // the phases kept cycling (reads disagree with writes): stopped, still recorded
    // Enabling, Fresh or Restore: the target may already have run and changed its data, and its
    // image is not verified bootable now. Stopped with the data as it is; freeing the slot keeps it.
    TargetMayHaveRun,
    DataNotSaved, // a Keep switch's live data has no copy: giving it up is refused (free the slot)
    // Prune outcomes (nothing recorded; the card is the truth and a retry plans afresh)
    Declined,         // the owner did not confirm the list: nothing removed
    PruneIncomplete,  // some confirmed copies are still on the card; each item says which and why
    PruneUnavailable, // removing copies is off: nothing shows which copies are this record's
};

const char *statusText(Status s);

} // namespace lc

#endif
