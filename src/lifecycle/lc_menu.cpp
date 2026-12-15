// Managed fixed-slot lifecycle: the owner's menu. Every action is an explicit owner choice;
// destructive or lossy ones ask for confirmation. With an operation pending this is the
// recovery screen, and nothing auto-launches until it is resolved. Which choices appear is
// decided in lc_choices (host-tested); this file only draws them.
#if defined(LAUNCHER_LIFECYCLE)
#include "app_registry.h"
#include "display.h"
#include "idf/launcher_platform.h"
#include "lc_choices.h"
#include "lc_device.h"
#include "lc_guard.h"
#include <SD.h>
#include <globals.h>
#include <vector>

using namespace lc;

namespace {
void none() {}

// Shows `labels` and returns the index chosen, or -1 (Esc).
int pick(const std::vector<String> &labels) {
    std::vector<Option> opts;
    for (const String &l : labels) opts.push_back({l, none});
    return loopOptions(opts);
}

bool confirm(const String &question) {
    displayRedStripe(question);
    return pick({"Confirm", "Cancel"}) == 0;
}

std::vector<String> packages() {
    struct V : Storage::NameVisitor {
        std::vector<String> names;
        void visit(const char *name) override {
            const char *slash = std::strrchr(name, '/');
            const char *base = slash ? slash + 1 : name;
            if (validAppId(base)) names.push_back(base);
        }
    } v;
    deviceStorage().list("/lc/pkg", v);
    return v.names;
}

// The copy numbers on the card; the engine verifies the one chosen.
std::vector<uint32_t> copies(const char *app) {
    Library lib(deviceStorage(), deviceHasher());
    std::vector<uint32_t> out;
    lib.listGenerations(app, out);
    return out;
}

// The durability barrier is a full power cycle with USB unplugged and a wait while off (the
// prompt asks for 10 seconds, an estimate), done by the owner: nothing shows that a software reset
// or a deep-sleep wake (which leave the card powered) makes its writes durable, so this triggers
// neither and the engine passes the barrier only in a boot that began from power-on. After it the
// pending switch comes up before anything boots (lcBootNeedsOwner), and "Resume" checks the copy
// again from the record. Until then any number of other reboots, or choosing Resume again now,
// only shows this again; Abort stays available.
void askForPowerCycle() { displayError(statusText(Status::NeedsReboot), true); }

// Launcher's own registry names the slot's tile; after a switch it would still show the previous
// app's name and backup links. Rewrite it from the record (Launcher's NVS, not lifecycle state).
void syncRegistry() {
    Engine *e = deviceEngine();
    ManagedLayout layout;
    if (!e || deviceLayout(layout) != LayoutState::Managed || e->load() != RecordLoad::Ok) return;
    const Record &r = e->record();
    if (r.slot.state != SlotState::Installed) return;
    Manifest m;
    Library lib(deviceStorage(), deviceHasher());
    LauncherAppMetadata app;
    app.label = layout.app.label;
    app.name = lib.loadManifest(r.slot.app.s, m) == Status::Ok ? String(m.name) : String(r.slot.app.s);
    app.spiffsLabel = layout.data.label;
    launcherRemoveAppMetadata(layout.app.label);
    launcherSaveAppMetadata(app);
}

void report(Status s) {
    refreshFence();
    if (s == Status::Ok) {
        syncRegistry();
        displayMsg("Done", true);
    } else if (s == Status::NeedsReboot) {
        askForPowerCycle();
    } else {
        displayError(statusText(s), true);
    }
}

void chooseAndSwitch(Engine &e) {
    std::vector<String> pkgs = packages();
    if (pkgs.empty()) {
        displayError("No packages in /lc/pkg", true);
        return;
    }
    int i = pick(pkgs);
    if (i < 0) return;
    const String app = pkgs[i];
    std::vector<SwitchOption> opts = switchOptions(e.record(), app.c_str(), copies(app.c_str()));
    std::vector<String> labels;
    for (const SwitchOption &o : opts) labels.push_back(o.label);
    i = pick(labels);
    if (i < 0) return;
    if (opts[i].choice == Choice::Fresh && !confirm(app + ": empty data?")) return;
    e.load();
    displayRedStripe("Switching to " + app + "...");
    report(e.beginSwitch({app.c_str(), opts[i].choice, opts[i].gen}));
}

// The prune confirmation: the whole list with sizes, "Cancel" first and selected; only the
// "Remove" line confirms (lc_choices).
bool askPrune(const std::vector<PrunePlan> &plans, void *) {
    std::vector<String> labels;
    for (const PruneLine &l : pruneConfirmLines(plans)) labels.push_back(l.label);
    displayRedStripe("Remove these old copies?");
    return pruneConfirmed(pick(labels));
}

// Keeps each package's newest two verified copies and its latest one. Afterwards every confirmed
// copy still on the card is listed with the reason, so a partial failure is never silent.
void pruneOldCopies(Engine &e) {
    std::vector<AppId> apps;
    for (const String &p : packages()) {
        AppId a;
        if (a.set(p.c_str())) apps.push_back(a);
    }
    displayRedStripe("Checking saved copies...");
    std::vector<PrunePlan> plans;
    const Status s = e.prune(apps, 2, askPrune, nullptr, plans);
    if (s == Status::Declined) return displayMsg(statusText(s), true);
    if (s == Status::Ok && plans.empty()) return displayMsg("Nothing to remove", true);
    size_t removed = 0;
    uint64_t freed = 0;
    std::vector<PruneLine> left = pruneOutcomeLines(plans, removed, freed);
    char size[16];
    sizeText(freed, size, sizeof size);
    String head = "Removed " + String(int(removed)) + " (" + size + ")";
    if (s == Status::Ok) return displayMsg(head, true);
    if (left.empty()) return displayError(statusText(s), true);
    head += ", " + String(int(left.size())) + " left: " + statusText(s);
    std::vector<String> labels;
    for (const PruneLine &l : left) labels.push_back(l.label);
    displayRedStripe(head);
    pick(labels);
}

void pendingMenu(Engine &e) {
    const Record &r = e.record();
    const String target = r.op.target.s;
    const String outgoing = r.op.outgoing.empty() ? String("slot empty") : String(r.op.outgoing.s);
    std::vector<PendingAction> actions = pendingActions(r, deviceStorage().present());
    std::vector<String> labels;
    for (PendingAction a : actions) {
        switch (a) {
            case PendingAction::Resume: labels.push_back("Resume switch to " + target); break;
            case PendingAction::Abort: labels.push_back("Abort, keep " + outgoing); break;
            case PendingAction::OtherCopy: labels.push_back("Use another saved copy"); break;
            case PendingAction::Fresh: labels.push_back("Start fresh (lose data)"); break;
            case PendingAction::Discard: labels.push_back("Free the slot"); break;
            case PendingAction::Leave: labels.push_back("Leave it for now"); break;
        }
    }
    displayRedStripe("Switch pending: " + target);
    int i = pick(labels);
    if (i < 0) return;
    switch (actions[i]) {
        case PendingAction::Resume: report(e.resume()); break;
        case PendingAction::Abort: report(e.abort()); break;
        case PendingAction::OtherCopy: {
            std::vector<uint32_t> nums = copies(target.c_str());
            std::vector<String> l;
            char buf[16];
            for (size_t k = nums.size(); k-- > 0;) {
                std::snprintf(buf, sizeof buf, "Copy %08lx", (unsigned long)nums[k]);
                l.push_back(buf);
            }
            int c = pick(l);
            if (c >= 0 && confirm("Lose the pinned copy?"))
                report(e.recover(Choice::Restore, nums[nums.size() - 1 - c]));
            break;
        }
        case PendingAction::Fresh:
            if (confirm(target + ": empty data?")) report(e.recover(Choice::Fresh, 0));
            break;
        case PendingAction::Discard:
            if (confirm("Free the slot? No data is lost")) report(e.discard());
            break;
        case PendingAction::Leave: break;
    }
}

void setupMenu(Engine &e) {
    std::vector<String> pkgs = packages();
    std::vector<String> labels;
    for (const String &p : pkgs) labels.push_back("Adopt as " + p);
    labels.push_back("Start empty");
    displayRedStripe("Managed slots: set up");
    int i = pick(labels);
    if (i < 0) return;
    if (size_t(i) < pkgs.size()) {
        if (!confirm("Slot data belongs to " + pkgs[i] + "?")) return;
        Status s = e.adopt(pkgs[i].c_str());
        if (s == Status::Ok) bondsOwnedBy(pkgs[i].c_str()); // its bonds in the store are its own
        report(s);
    } else if (confirm("Discard slot app and data?")) {
        report(e.discard());
    }
}
} // namespace

bool lcMenuAvailable() { return fence().mode != FenceMode::Unmanaged; }

bool lcBootNeedsOwner() {
    const FenceState &f = fence();
    return f.mode != FenceMode::Unmanaged && (f.mode != FenceMode::Managed || f.pending || f.needsSetup);
}

void lcShowMenu() {
    refreshFence();
    ManagedLayout layout;
    LayoutState state = deviceLayout(layout);
    if (state == LayoutState::Unmanaged) {
        displayError("No managed layout", true);
        return;
    }
    Engine *e = deviceEngine();
    if (state != LayoutState::Managed || !e) {
        displayError("Layout mismatch: host recovery", true);
        return;
    }
    RecordLoad rl = e->load();
    if (rl == RecordLoad::Blank) return setupMenu(*e);
    if (rl != RecordLoad::Ok) {
        displayError(
            String(statusText(
                rl == RecordLoad::Ambiguous ? Status::RecordAmbiguous
                : rl == RecordLoad::Foreign ? Status::LayoutMismatch
                                            : Status::RecordCorrupt
            )) + ": host recovery",
            true
        );
        return;
    }
    if (e->record().pending()) return pendingMenu(*e);

    const Record &r = e->record();
    enum Item { Launch, Save, Switch, Prune, Discard };
    std::vector<Item> items;
    std::vector<String> labels;
    if (e->launchAllowed()) {
        items.push_back(Launch);
        labels.push_back("Launch " + String(r.slot.app.s));
    }
    // Save needs the slot to hold the data's owner (the engine checks it, #77); a freed slot
    // keeps its data's owner until a switch captures it.
    if (r.data.state == DataState::Owned && r.slot.state == SlotState::Installed &&
        r.slot.app == r.data.owner) {
        items.push_back(Save);
        labels.push_back("Save " + String(r.data.owner.s) + " data");
    }
    items.push_back(Switch);
    labels.push_back("Switch app");
    items.push_back(Prune);
    labels.push_back("Remove old copies");
    items.push_back(Discard);
    labels.push_back("Free the slot");
    String head = r.slot.state == SlotState::Installed ? String(r.slot.app.s) : String("-");
    head += " / data: ";
    head += r.data.state == DataState::Owned ? String(r.data.owner.s) : String("free");
    displayRedStripe(head);
    int i = pick(labels);
    if (i < 0) return;
    switch (items[i]) {
        case Launch: launcherBootAppByLabel(layout.app.label); break;
        case Save: {
            uint32_t gen = 0;
            displayRedStripe("Saving...");
            report(e->save(gen));
            break;
        }
        case Switch: chooseAndSwitch(*e); break;
        case Prune: pruneOldCopies(*e); break;
        case Discard:
            if (confirm("Free the slot? Its data is kept")) report(e->discard());
            break;
    }
}

#endif
