// Managed fixed-slot lifecycle: the layout policy.
//
// A policy is data: the exact partition table a managed device must have, each region with its
// role. Residency is a role, not code: the engine manages the one ManagedApp/ManagedData pair and
// only protects Resident regions from legacy writes. A device whose table has no record
// partition is unmanaged, and the fork behaves as stock Launcher there. A table with a record
// partition that doesn't match the policy exactly is a mismatch, and everything managed fails
// closed.
#ifndef LAUNCHER_LC_LAYOUT_H
#define LAUNCHER_LC_LAYOUT_H

#include "lc_types.h"

namespace lc {

// Explicit values: the record's layout fingerprint hashes them (a persisted format).
enum class Role : uint8_t {
    System = 0,
    Launcher = 1,
    Resident = 2,
    ManagedApp = 3,
    ManagedData = 4,
    Record = 5
};

// At most this many non-system regions: the fence protects each, plus the boot area and otadata.
constexpr size_t kMaxProtectedRegions = 10;

struct Region {
    char label[17];
    uint8_t type;
    uint8_t subtype;
    uint32_t offset;
    uint32_t size;
    Role role;
};

struct Policy {
    const Region *regions;
    size_t count;
    uint32_t flashSize;
    uint32_t recordSectors; // K: the record ring's length in 4 KiB sectors (2 = an A/B pair)
};

// One partition-table entry as the policy sees it.
struct TableEntry {
    uint8_t type;
    uint8_t subtype;
    uint32_t offset;
    uint32_t size;
    char label[17];
    uint32_t flags; // encrypted / readonly change how flash behaves: a managed table has none
};

enum class LayoutState : uint8_t { Unmanaged, Managed, Mismatch };

struct ManagedLayout {
    Region app;
    Region data;
    Region record;
    uint32_t recordSectors;
};

inline bool overlaps(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) {
    return alen && blen && a < b + blen && b < a + alen;
}

// The policy is well formed: exactly one ManagedApp, ManagedData and Record region, sector
// aligned, inside flash and not overlapping, at most kMaxProtectedRegions non-system regions,
// and a ring of at least two sectors that fits the record region. A malformed policy makes every
// table a mismatch.
bool policyValid(const Policy &policy);

// Classifies a partition table against `policy`; fills `out` when Managed.
LayoutState resolveLayout(const Policy &policy, const TableEntry *entries, size_t count, ManagedLayout &out);

// The Cardputer ADV C/S2 layout after Stage 8 plus the proposed record partition.
const Policy &cardputerAdvPolicy();

} // namespace lc

#endif
