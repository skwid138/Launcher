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
    if (r.op.phase == Phase::Writing && cardPresent) {
        out.push_back(PendingAction::OtherCopy);
        out.push_back(PendingAction::Fresh);
    }
    if (!early) out.push_back(PendingAction::Discard);
    out.push_back(PendingAction::Leave);
    return out;
}

} // namespace lc
#endif
