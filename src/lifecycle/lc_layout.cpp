#if defined(LAUNCHER_LIFECYCLE)
#include "lc_layout.h"

namespace lc {

namespace {
bool sameEntry(const Region &r, const TableEntry &e) {
    return r.type == e.type && r.subtype == e.subtype && r.offset == e.offset && r.size == e.size &&
           std::strncmp(r.label, e.label, 16) == 0 && e.flags == 0;
}

const Region *findRole(const Policy &p, Role role) {
    for (size_t i = 0; i < p.count; ++i)
        if (p.regions[i].role == role) return &p.regions[i];
    return nullptr;
}

// A table claims to be managed when any entry looks like the record partition, by its type and
// subtype or by its label. Matching either is enough to fail closed on a damaged table.
bool claimsManaged(const Region &record, const TableEntry *entries, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const TableEntry &e = entries[i];
        if ((e.type == record.type && e.subtype == record.subtype) ||
            std::strncmp(e.label, record.label, 16) == 0)
            return true;
    }
    return false;
}
} // namespace

bool policyValid(const Policy &p) {
    if (!p.regions || p.count == 0 || p.flashSize == 0) return false;
    size_t apps = 0, datas = 0, records = 0, nonSystem = 0;
    for (size_t i = 0; i < p.count; ++i) {
        const Region &r = p.regions[i];
        if (r.size == 0 || r.offset % kSector || r.size % kSector) return false;
        if (r.role != Role::System && ++nonSystem > kMaxProtectedRegions) return false;
        if (r.offset > p.flashSize || r.size > p.flashSize - r.offset) return false;
        if (r.role == Role::ManagedApp) ++apps;
        if (r.role == Role::ManagedData) ++datas;
        if (r.role == Role::Record) ++records;
        for (size_t j = i + 1; j < p.count; ++j)
            if (overlaps(r.offset, r.size, p.regions[j].offset, p.regions[j].size)) return false;
    }
    const Region *rec = findRole(p, Role::Record);
    return apps == 1 && datas == 1 && records == 1 && p.recordSectors >= 2 &&
           p.recordSectors <= rec->size / kSector;
}

LayoutState resolveLayout(const Policy &p, const TableEntry *entries, size_t count, ManagedLayout &out) {
    const Region *record = findRole(p, Role::Record);
    if (!record) return LayoutState::Mismatch;
    if (!claimsManaged(*record, entries, count)) return LayoutState::Unmanaged;
    if (!policyValid(p) || count != p.count) return LayoutState::Mismatch;
    for (size_t i = 0; i < p.count; ++i) {
        bool found = false;
        for (size_t j = 0; j < count && !found; ++j) found = sameEntry(p.regions[i], entries[j]);
        if (!found) return LayoutState::Mismatch;
    }
    out.app = *findRole(p, Role::ManagedApp);
    out.data = *findRole(p, Role::ManagedData);
    out.record = *record;
    out.recordSectors = p.recordSectors;
    return LayoutState::Managed;
}

// Post-Stage-8 Cardputer ADV layout (C/S2, fixed slots) plus the proposed record partition: a
// custom-type entry (the bootloader ignores custom types; stock install and delete never remove
// it, but stock compaction and partition edits would move it, hence the fence) at the end of
// flash, 64 KiB, its first eight sectors the record ring. Creating that entry is a separate,
// owner-gated table write; without it the device is unmanaged. Labels identify entries for
// matching only: the protection comes from the fence (lc_guard), keyed by offsets.
static const Region kCardputerAdv[] = {
    {"nvs",      0x01, 0x02, 0x9000,   0x5000,   Role::System     },
    {"otadata",  0x01, 0x00, 0xE000,   0x2000,   Role::System     },
    {"app0",     0x00, 0x20, 0x10000,  0x150000, Role::Launcher   },
    {"coredump", 0x01, 0x03, 0x160000, 0x10000,  Role::System     },
    {"meshco",   0x00, 0x10, 0x170000, 0x170000, Role::Resident   },
    {"mcdata",   0x01, 0x82, 0x2E0000, 0x70000,  Role::Resident   },
    {"bitpir",   0x00, 0x11, 0x350000, 0x3E0000, Role::ManagedApp },
    {"spiffs",   0x01, 0x82, 0x730000, 0x70000,  Role::ManagedData},
    {"lcrec",    0x40, 0x00, 0x7F0000, 0x10000,  Role::Record     },
};

const Policy &cardputerAdvPolicy() {
    static const Policy p = {kCardputerAdv, sizeof kCardputerAdv / sizeof kCardputerAdv[0], 0x800000, 8};
    return p;
}

} // namespace lc
#endif
