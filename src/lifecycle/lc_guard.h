// Managed fixed-slot lifecycle: the fence against legacy Launcher paths.
//
// On a managed device, stock flows that would write the protected ranges, rewrite the table,
// select or clear the boot target, or install would bypass the record's ownership and
// interruption contract. Launcher's own write primitives and entry points ask these functions
// first. This is a safeguard inside this Launcher build only: any firmware that runs is still
// privileged and can write any flash.
//
// Modes: Unmanaged (no record partition: stock behaviour), Managed (layout matches the policy;
// decisions follow the record), Blocked (a record partition exists but the layout doesn't match,
// or the record is blank, corrupt, ambiguous or unreadable: fail closed), Unknown (not yet
// initialised: treated as Blocked).
#ifndef LAUNCHER_LC_GUARD_H
#define LAUNCHER_LC_GUARD_H

#include <cstddef>
#include <cstdint>

// The refusals legacy entry points show.
#define LC_REFUSED_LAYOUT "Locked: managed slots"   // installs, delete, table and partition edits
#define LC_REFUSED_STATE "Saved state is protected" // card changes under /lc/state
#define LC_REFUSED_DATA "Save it from LC instead"   // stock backups of the managed data slot

#if defined(LAUNCHER_LIFECYCLE)
#include "lc_layout.h"
#include "lc_record.h"

namespace lc {

enum class FenceMode : uint8_t { Unknown, Unmanaged, Managed, Blocked };

struct FenceState {
    FenceMode mode = FenceMode::Unknown;
    static constexpr size_t kMaxRanges = 12;
    uint32_t start[kMaxRanges] = {};
    uint32_t size[kMaxRanges] = {};
    size_t count = 0;        // protected ranges
    uint32_t dataOffset = 0; // the managed data slot
    uint32_t dataSize = 0;
    uint8_t appSubtype = 0;  // the managed app slot's OTA subtype
    bool pending = false;    // an operation is recorded
    bool launchOk = false;   // the managed app may boot
    bool needsSetup = false; // blank record: the owner must adopt or discard first
};

// Builds the fence from the layout classification and the record. `layout` is used when
// Managed; otherwise the policy's own regions are protected.
void buildFence(
    FenceState &f, LayoutState state, const ManagedLayout &layout, const Policy &policy, RecordLoad record,
    bool pending, bool launchOk
);

bool fenceRangeWrite(const FenceState &f, uint32_t addr, uint32_t len);
bool fenceTableWrite(const FenceState &f);
bool fenceBootSelect(const FenceState &f, uint8_t subtype);
bool fenceBootClear(const FenceState &f);
bool fenceAutoLaunch(const FenceState &f, int selectedSubtype); // -1: no OTA app selected
bool fenceInstall(const FenceState &f);
bool fenceBackupRead(const FenceState &f, uint32_t addr, uint32_t len);
// Changes (delete, rename, overwrite, create) to `path` on the card: refused for "/lc",
// "/lc/state" and everything under it, after resolving the path as FatFs would. Not normalised:
// non-ASCII case folding (FatFs code page 850). USB mass storage bypasses this entirely.
bool fenceSdPathChange(const FenceState &f, const char *path);

FenceState &fence();

} // namespace lc

// Called by legacy Launcher code; each logs a refusal to the console.
bool lcAllowRangeWrite(uint32_t addr, uint32_t len, const char *who);
bool lcAllowTableWrite(const char *who);
bool lcAllowBootSelect(uint8_t subtype, const char *who);
bool lcAllowBootClear(const char *who);
bool lcAllowAutoLaunch();
bool lcAllowInstall(const char *who);
bool lcAllowBackupRead(uint32_t addr, uint32_t len, const char *who);
bool lcAllowSdPathChange(const char *path, const char *who);
// Reads the table and the record and rebuilds the fence. Call before anything else at boot.
void lcFenceInit();

#else

inline bool lcAllowRangeWrite(uint32_t, uint32_t, const char *) { return true; }
inline bool lcAllowTableWrite(const char *) { return true; }
inline bool lcAllowBootSelect(uint8_t, const char *) { return true; }
inline bool lcAllowBootClear(const char *) { return true; }
inline bool lcAllowAutoLaunch() { return true; }
inline bool lcAllowInstall(const char *) { return true; }
inline bool lcAllowBackupRead(uint32_t, uint32_t, const char *) { return true; }
inline bool lcAllowSdPathChange(const char *, const char *) { return true; }
inline void lcFenceInit() {}

#endif

#endif
