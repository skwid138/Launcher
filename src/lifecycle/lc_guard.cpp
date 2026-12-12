#if defined(LAUNCHER_LIFECYCLE)
#include "lc_guard.h"
#include <cctype>

namespace lc {

namespace {
// Bootloader, partition table and otadata: legacy code reaches them only through the fenced
// table and boot-selection functions, but a raw write there is never legitimate either.
constexpr uint32_t kBootAreaEnd = 0x9000;
constexpr uint32_t kOtadata = 0xE000, kOtadataSize = 0x2000;

// Returns false when the table is full: a range that can't be protected makes the fence fail
// closed (Blocked), never silently open.
bool add(FenceState &f, uint32_t start, uint32_t size) {
    if (f.count >= FenceState::kMaxRanges) return false;
    f.start[f.count] = start;
    f.size[f.count] = size;
    ++f.count;
    return true;
}

bool managedOrBlocked(const FenceState &f) { return f.mode != FenceMode::Unmanaged; }

// The path as FatFs resolves it (FatFs R0.15, ff.c create_name, LFN enabled as in ESP-IDF's
// default configuration): '\\' is a separator like '/', repeated separators collapse, trailing
// dots and spaces of each segment are dropped, and ASCII case is ignored. Writes `out`
// ("/seg/seg"); false if a segment ends up empty (FatFs refuses such a path) or `out` is full.
bool fatPath(const char *in, char *out, size_t cap) {
    size_t n = 0;
    const char *p = in;
    for (;;) {
        while (*p == '/' || *p == '\\') ++p;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/' && *p != '\\') ++p;
        const char *end = p;
        while (end > seg && (end[-1] == '.' || end[-1] == ' ')) --end;
        if (end == seg) return false;
        if (n + 1 + size_t(end - seg) >= cap) return false;
        out[n++] = '/';
        for (const char *c = seg; c < end; ++c) out[n++] = char(std::tolower((unsigned char)*c));
    }
    if (n == 0) out[n++] = '/';
    out[n] = '\0';
    return true;
}
} // namespace

FenceState &fence() {
    static FenceState f;
    return f;
}

void buildFence(
    FenceState &f, LayoutState state, const ManagedLayout &layout, const Policy &policy, RecordLoad record,
    bool pending, bool launchOk
) {
    f = FenceState();
    if (state == LayoutState::Unmanaged) {
        f.mode = FenceMode::Unmanaged;
        return;
    }
    bool complete = add(f, 0, kBootAreaEnd) && add(f, kOtadata, kOtadataSize);
    for (size_t i = 0; i < policy.count; ++i) {
        const Region &r = policy.regions[i];
        if (r.role != Role::System) complete = add(f, r.offset, r.size) && complete;
        if (r.role == Role::ManagedData) {
            f.dataOffset = r.offset;
            f.dataSize = r.size;
        }
        if (r.role == Role::ManagedApp) f.appSubtype = r.subtype;
    }
    if (state == LayoutState::Managed) {
        // The resolved layout matched the policy exactly; use it for the managed pair.
        f.dataOffset = layout.data.offset;
        f.dataSize = layout.data.size;
        f.appSubtype = layout.app.subtype;
    }
    f.pending = pending;
    f.needsSetup = record == RecordLoad::Blank;
    const bool usable = complete && state == LayoutState::Managed &&
                        (record == RecordLoad::Ok || record == RecordLoad::Blank);
    f.mode = usable ? FenceMode::Managed : FenceMode::Blocked;
    f.launchOk = f.mode == FenceMode::Managed && record == RecordLoad::Ok && !pending && launchOk;
}

bool fenceRangeWrite(const FenceState &f, uint32_t addr, uint32_t len) {
    if (f.mode == FenceMode::Unmanaged) return true;
    if (f.mode != FenceMode::Managed) return false;
    for (size_t i = 0; i < f.count; ++i)
        if (overlaps(addr, len ? len : 1, f.start[i], f.size[i])) return false;
    return true;
}

bool fenceTableWrite(const FenceState &f) { return !managedOrBlocked(f); }

bool fenceBootSelect(const FenceState &f, uint8_t subtype) {
    if (f.mode == FenceMode::Unmanaged) return true;
    if (f.mode == FenceMode::Unknown) return false;
    return subtype != f.appSubtype || f.launchOk;
}

bool fenceBootClear(const FenceState &f) { return !managedOrBlocked(f); }

bool fenceAutoLaunch(const FenceState &f, int selectedSubtype) {
    if (f.mode == FenceMode::Unmanaged) return true;
    // Nothing boots by itself while the owner has a decision to make.
    if (f.mode != FenceMode::Managed || f.pending || f.needsSetup) return false;
    return selectedSubtype != f.appSubtype || f.launchOk;
}

bool fenceInstall(const FenceState &f) { return !managedOrBlocked(f); }

bool fenceBackupRead(const FenceState &f, uint32_t addr, uint32_t len) {
    if (f.mode == FenceMode::Unmanaged) return true;
    // A legacy backup of the managed data slot is filed by registry links, not by owner
    // (skwid138/cardputer-lab#77); the lifecycle's own save replaces it there.
    return f.mode != FenceMode::Unknown && !overlaps(addr, len ? len : 1, f.dataOffset, f.dataSize);
}

bool fenceSdPathChange(const FenceState &f, const char *path) {
    if (f.mode == FenceMode::Unmanaged || !path) return true;
    // Compare the path FatFs would open, not the text: "/LC\\state.", "//lc/state" and
    // "/lc /state" all name the saved-state directory. A path FatFs can't resolve, or one too
    // long to check, is refused (it can't be shown not to alias the protected tree).
    char p[kPathMax * 2];
    if (!fatPath(path, p, sizeof p)) return false;
    if (std::strcmp(p, "/lc") == 0 || std::strcmp(p, "/lc/state") == 0) return false;
    return std::strncmp(p, "/lc/state/", 10) != 0;
}

} // namespace lc
#endif
