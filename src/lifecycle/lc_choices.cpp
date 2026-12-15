#if defined(LAUNCHER_LIFECYCLE)
#include "lc_choices.h"
#include <cstdio>

namespace lc {

namespace {
SwitchOption option(Choice c, uint32_t gen, const char *label) {
    SwitchOption o;
    o.choice = c;
    o.gen = gen;
    std::snprintf(o.label, sizeof o.label, "%s", label);
    return o;
}
} // namespace

std::vector<SwitchOption>
switchOptions(const Record &r, const char *app, const std::vector<uint32_t> &copies) {
    std::vector<SwitchOption> out;
    const GenRef *latest = nullptr;
    for (const LatestMark &m : r.marks)
        if (!m.app.empty() && m.app.equals(app)) latest = &m.gen;
    char label[40];
    if (latest) {
        std::snprintf(label, sizeof label, "Restore latest copy (%08lx)", (unsigned long)latest->gen);
        out.push_back(option(Choice::Restore, 0, label));
    }
    for (size_t i = copies.size(); i-- > 0;) {
        if (latest && copies[i] == latest->gen) continue;
        std::snprintf(label, sizeof label, "Restore copy %08lx", (unsigned long)copies[i]);
        out.push_back(option(Choice::Restore, copies[i], label));
    }
    if (r.data.state == DataState::Owned && r.data.owner.equals(app))
        out.push_back(option(Choice::Keep, 0, "Keep its current data"));
    out.push_back(option(Choice::Fresh, 0, "Start with empty data"));
    return out;
}

std::vector<PendingAction> pendingActions(const Record &r, bool cardPresent) {
    std::vector<PendingAction> out;
    if (!r.pending()) return out;
    out.push_back(PendingAction::Resume);
    const bool early = r.op.phase == Phase::Leaving || r.op.phase == Phase::Captured;
    if (early) out.push_back(PendingAction::Abort);
    // A Keep switch's data was never captured: it is the app's only copy (the engine refuses too).
    if (r.op.phase == Phase::Writing && cardPresent && r.op.choice != Choice::Keep) {
        out.push_back(PendingAction::OtherCopy);
        out.push_back(PendingAction::Fresh);
    }
    if (!early) out.push_back(PendingAction::Discard);
    out.push_back(PendingAction::Leave);
    return out;
}

void sizeText(uint64_t bytes, char *out, size_t cap) {
    if (bytes < 1024) {
        std::snprintf(out, cap, "%lu B", (unsigned long)bytes);
    } else if (bytes < 1024 * 1024) {
        std::snprintf(out, cap, "%lu KB", (unsigned long)((bytes + 1023) / 1024));
    } else {
        const uint64_t tenths = (bytes * 10 + 1024 * 1024 - 1) / (1024 * 1024);
        std::snprintf(out, cap, "%lu.%lu MB", (unsigned long)(tenths / 10), (unsigned long)(tenths % 10));
    }
}

namespace {
PruneLine line(const char *app, const PruneItem &item, const char *note) {
    char size[16];
    sizeText(item.size, size, sizeof size);
    PruneLine l;
    std::snprintf(
        l.label,
        sizeof l.label,
        "%s %08lx %s%s%s",
        app,
        (unsigned long)item.gen,
        item.unfinished ? "unfinished " : "",
        size,
        note
    );
    return l;
}
} // namespace

std::vector<PruneLine> pruneConfirmLines(const std::vector<PrunePlan> &plans) {
    std::vector<PruneLine> out(2);
    size_t n = 0;
    uint64_t total = 0;
    for (const PrunePlan &p : plans)
        for (const PruneItem &item : p.items) {
            out.push_back(line(p.app.s, item, ""));
            ++n;
            total += item.size;
        }
    char size[16];
    sizeText(total, size, sizeof size);
    std::snprintf(out[0].label, sizeof out[0].label, "Cancel");
    std::snprintf(
        out[kPruneRemoveLine].label,
        sizeof out[kPruneRemoveLine].label,
        "Remove %lu %s, %s",
        (unsigned long)n,
        n == 1 ? "copy" : "copies",
        size
    );
    return out;
}

std::vector<PruneLine>
pruneOutcomeLines(const std::vector<PrunePlan> &plans, size_t &removed, uint64_t &freed) {
    std::vector<PruneLine> out;
    removed = 0;
    freed = 0;
    for (const PrunePlan &p : plans)
        for (const PruneItem &item : p.items) {
            const char *note = nullptr;
            switch (item.result) {
                case PruneResult::Removed:
                    ++removed;
                    freed += item.size;
                    break;
                case PruneResult::NotTried: note = ": not tried, kept"; break;
                case PruneResult::Failed: note = ": remove failed, kept"; break;
                case PruneResult::FileLeft: note = ": file left, retry"; break;
                case PruneResult::Changed: note = ": changed, kept"; break;
                case PruneResult::Unknown: note = ": state unknown, retry"; break;
            }
            if (note) out.push_back(line(p.app.s, item, note));
        }
    return out;
}

} // namespace lc
#endif
