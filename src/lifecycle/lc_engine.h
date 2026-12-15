// Managed fixed-slot lifecycle: the switching state machine.
//
// A switch replaces the managed slot's app with another package from the SD library:
//
//   Leaving   the operation is recorded; the outgoing image is disabled (its first 16 header
//             bytes programmed to 0x00) BEFORE its data is captured, so it can't run and write
//             after the capture; then the data slot's owner's live content is copied to a new
//             generation and verified.
//   Captured  durability barrier: the copy must be read back and verified again in a LATER boot
//             that began from power-on (the owner switches the device off with USB unplugged
//             and on again) before anything overwrites its source. A software, deep-sleep,
//             panic, USB or task-, interrupt- or RTC-watchdog reset doesn't pass it: nothing
//             shows that those make the card's writes durable. A power-on boot is necessary,
//             not sufficient: on the ESP32-S3 a super-watchdog chip reset reports power-on too,
//             with the card still powered.
//   Writing   the slot and data are recorded in flux for the target; the image is written with
//             its magic byte held at 0xFF (not bootable) and verified against the manifest's
//             digest; the data is restored from the pinned generation, erased for an explicit
//             fresh start, or kept (same app, same state format), and verified.
//   Enabling  the record names the target as owner of both; the data is checked again, the
//             magic byte is programmed 0xFF -> 0xE9 last, and the image must then pass the full
//             digest and the bootloader's own check, or it is disabled again; then the
//             operation is cleared. Once the magic is, or was, 0xE9 a software reset may have
//             started the target, which then writes its own data: from there a Fresh or Restore
//             data step is never redone over data that no longer reads as chosen. Resume finishes
//             on a verified, bootable target, rewrites the image only while the data still reads
//             exactly as chosen, and otherwise stops with the data as it is (TargetMayHaveRun; a
//             failed read or hash changes nothing). Freeing the slot then keeps the data as the
//             target's.
//
// Image gate states (classify()), relative to an expected image (digest D, length L):
//   Enabled   first byte 0xE9, SHA-256 of the slot's first L bytes = D, and the bootloader's own
//             check passes. Never just "the first byte reads 0xE9": a torn erase of sector 0 can
//             leave 0xE9 over garbage.
//   Disabled  the first 16 header bytes all zero (magic, chip id and the hashed header all fail).
//   Pending   first byte 0xFF and SHA-256 of (0xE9, slot bytes 1..L) = D: written, not bootable.
//   Unknown   anything else; never trusted, never launched.
//
// Every step is idempotent from the record in force, so a power cut anywhere is resumed by
// resume(). Nothing silently adopts or falls back: a missing or changed generation stops the
// operation until the owner chooses (recover(), or discard() once the outgoing data is safe).
// Nothing gives an owner's live data up without a copy past the barrier: discard() keeps the
// data's owner, and recover() refuses a Keep switch.
// What this does not do: contain a firmware that writes flash outside its own data (admission
// excludes known ones), capture NVS or volatile state, or prove SD durability beyond "read back
// intact after a power cycle".
#ifndef LAUNCHER_LC_ENGINE_H
#define LAUNCHER_LC_ENGINE_H

#include "lc_layout.h"
#include "lc_record.h"
#include "lc_store.h"

namespace lc {

// A prune, as the owner confirms it and as it ended. Not persisted.
enum class PruneResult : uint8_t {
    NotTried, // not attempted: unconfirmed, an earlier item failed, or the card could not be read
    Removed,  // neither of its files is on the card any more
    Failed,   // a listing shows it still there: still a saved state (or unfinished copy) as shown
    FileLeft, // its sidecar went, its copy file stayed: no longer a saved state; offered again
    Changed,  // no longer what the owner was shown (or now the latest kept state): left alone
    Unknown,  // removal attempted, but the card could not be listed afterwards, or what it lists
              // disagrees with what it reported: state unknown
};
struct PruneItem {
    uint32_t gen;    // the number its files are named by
    uint32_t size;   // bytes of its copy file
    Digest sha;      // a saved state's recorded digest (zero for an unfinished copy)
    bool unfinished; // a failed attempt's copy without a sidecar, never a saved state
    PruneResult result;
};
struct PrunePlan {
    AppId app;
    std::vector<PruneItem> items; // saved states oldest first, then unfinished copies
};

// Names the managed slots and the record placement; every record copy carries it, so a record
// is never read under another layout. A persisted format (golden test in the host suite).
Digest layoutFingerprint(Hasher &sha, const ManagedLayout &layout, bool &ok);

class Engine {
public:
    // `session` identifies this boot; it must differ between boots. `afterPowerOn`: this boot
    // began with a power-on reset; only such a boot passes the durability barrier, which takes it
    // as the owner's power cycle after every write of an earlier boot.
    Engine(
        Flash &flash, Storage &sd, Hasher &sha, ImageCheck &check, const ManagedLayout &layout,
        uint32_t session, bool afterPowerOn
    );
    Engine(const Engine &) = delete; // its fenced flash refers back to it
    Engine &operator=(const Engine &) = delete;

    RecordLoad load();
    RecordLoad recordState() const { return state_; }
    const Record &record() const { return rec_; }

    // Owner decisions on a blank record (first provisioning). Never automatic.
    // The slot's current image is the named package (by digest) and its data is that app's.
    Status adopt(const char *app);
    // Disables the slot's image and frees the slot. Allowed on a blank record, with nothing
    // pending, or once an operation is past its barrier (Writing, Enabling). Data the record
    // names an owner for keeps that owner: it can be the owner's only copy of its newest state (a
    // Keep switch never captures it, a target that ran wrote its own, a save of this boot hasn't
    // passed the barrier), so only a later switch overwrites it, after capturing it under the
    // barrier. Data in flux (a Fresh or Restore target being written, or enabled but never
    // started: its magic never complete) has no owner yet and is freed; the outgoing data then
    // already has a copy past the barrier. On a blank record the data is freed too: no owner was
    // ever recorded. Refused (OwnerUnknown), changing nothing, while nothing is pending and the
    // slot no longer holds the data's owner: nothing vouches for whose data it is.
    Status discard();

    // A verified copy of the data owner's live data; `gen` receives its generation.
    Status save(uint32_t &gen);

    struct Request {
        const char *app;
        Choice choice;
        uint32_t gen; // Choice::Restore: the generation, or 0 for the app's latest kept copy
    };
    Status beginSwitch(const Request &req);
    Status resume();
    // Only before anything in the slots was overwritten (Leaving, Captured): re-enables the
    // outgoing image (from its package if it was disabled) and clears the operation.
    Status abort();
    // Writing phase only, when the pinned generation can't be used: the owner accepts its loss
    // and chooses a deliberate fresh start or another verified generation. Refused for a Keep
    // switch (DataNotSaved): its data is the app's live data, never captured, and would be lost;
    // freeing the slot keeps it, and a later switch captures it first.
    Status recover(Choice choice, uint32_t gen);
    // The owner's "remove old copies". Off: a saved copy carries no record identity, so nothing on
    // the card shows that a copy is this record's rather than another managed unit's or an older
    // lineage's, whose only or latest copy it may be. Returns PruneUnavailable with `plans` empty,
    // without reading the card or asking (BadRequest without `ask`). Re-enabling needs an owner
    // decision; see prune() in lc_engine.cpp.
    using PruneAsk = bool (*)(const std::vector<PrunePlan> &plans, void *ctx);
    Status prune(
        const std::vector<AppId> &apps, size_t keep, PruneAsk ask, void *ctx, std::vector<PrunePlan> &plans
    );

    // The managed app may boot now: valid record, nothing pending, the slot's app owns the data
    // and its image classifies as Enabled.
    bool launchAllowed();

    enum class Gate : uint8_t { Enabled, Disabled, Pending, Unknown };
    Gate classify(const Digest &image, uint32_t size);

    // Called with the app about to become bootable, before its magic byte is programmed (and
    // again on every retry). Launcher uses it to drop state it keys by slot rather than by app,
    // such as NimBLE bonds, so nothing of the previous app reaches the next one. Returning false
    // keeps the image held and the operation pending.
    using EnableHook = bool (*)(const char *app, void *ctx);
    void onEnable(EnableHook hook, void *ctx) {
        hook_ = hook;
        hookCtx_ = ctx;
    }

    // A switch passes Leaving, Captured, Writing and Enabling once, and can step back once (a
    // lost capture: Captured -> Leaving; or an image to rewrite: Enabling -> Writing). Eight
    // steps cover that with room to spare; past them the phases disagree with what flash reads
    // back (a marginal cell): stop, rather than rewrite the slot in a loop.
    static constexpr int kMaxPhaseSteps = 8;

private:
    // The removal mechanics prune() used before it was turned off, kept unchanged and reachable
    // only from the host tests (friend), so that re-enabling starts from reviewed, tested code.
    // NOT safe as they are: planPrune protects only this record's latest marks.
    friend struct PruneMechanicsTest;
    // What a prune of `app` would remove, removing nothing: verified generations beyond the
    // newest `keep`, never the one holding its latest kept state, and the files of failed
    // attempts (a copy without a sidecar, offered only when it reads and is not the latest kept
    // state's). Never with an operation pending.
    Status planPrune(const char *app, size_t keep, PrunePlan &plan);
    // Plans every app in `apps`, hands the whole list to `ask`, and removes nothing unless `ask`
    // returns true for exactly that list (the menu returned true only for its explicit "Remove"
    // line; cancel, Esc and leaving the screen remove nothing). Then removes the items in order,
    // each only if it is still what was shown, and stops at the first one the card fails to
    // remove or can't show; each item's result says what a complete listing of the card shows
    // now. Returns Ok with `plans` empty when there is nothing to remove, Declined when the owner
    // said no, Ok when every item went, PruneIncomplete or NoSd otherwise; on an error before the
    // question, `plans` is empty. Nothing is recorded: a retry plans afresh.
    Status pruneUnchecked(
        const std::vector<AppId> &apps, size_t keep, PruneAsk ask, void *ctx, std::vector<PrunePlan> &plans
    );
    PruneResult removeItem(const char *app, const PruneItem &item);

    Status ready() const;
    Status advance();
    Status leaving();
    Status captured();
    Status toWriting();
    Status writing();
    Status enabling();
    Status keepTargetsData(uint8_t head, bool same);
    Status finish();
    bool commit();
    bool needsSave() const;
    const GenRef *latestOf(const char *app) const;
    void setLatest(const AppId &app, const GenRef &gen);
    uint32_t reserveGeneration(const char *app);
    bool latestHolds(const Digest &live);
    bool roomForCopy();
    bool dataIsAsChosen(bool &asChosen);
    Status slotHolds(const AppId &app, const Digest &image, uint32_t size);

    bool imageHead(uint8_t &head);
    bool hashRange(uint32_t addr, uint32_t len, const uint8_t *header, size_t headerLen, Digest &out);
    bool slotImageIs(const Digest &image, uint32_t size);
    bool imageIs(const Digest &image, uint32_t size, bool &same);
    Status enableImage(const AppId &app, const Digest &image, uint32_t size);
    bool eraseRange(uint32_t addr, uint32_t len);
    bool allFF(uint32_t addr, uint32_t len);
    bool readsAllFF(uint32_t addr, uint32_t len, bool &ff);
    Status disableImage();
    Status writeImage(Manifest &m);
    Status
    packageFirstSector(const AppId &app, const Digest &image, uint32_t size, uint8_t *buf, uint32_t &n);
    Status restoreHeader(const AppId &app, const Digest &image, uint32_t size);
    Status checkPackage(const char *app, Manifest &m);
    bool writable(uint32_t addr, uint32_t len) const;
    bool barrierPassed(uint32_t writtenIn) const;

    class Fenced : public Flash {
    public:
        Fenced(Flash &f, const Engine &e) : f_(f), e_(e) {}
        bool read(uint32_t a, void *b, size_t n) override { return f_.read(a, b, n); }
        bool erase(uint32_t a, uint32_t n) override { return e_.writable(a, n) && f_.erase(a, n); }
        bool program(uint32_t a, const void *b, size_t n) override {
            return e_.writable(a, uint32_t(n)) && f_.program(a, b, n);
        }

    private:
        Flash &f_;
        const Engine &e_;
    };

    bool fingerprintOk_ = false; // set while constructing store_, so declared before it
    Fenced flash_;
    Storage &sd_;
    Hasher &sha_;
    ImageCheck &check_;
    ManagedLayout layout_;
    uint32_t session_;
    bool afterPowerOn_;
    RecordStore store_;
    Library lib_;
    Record rec_;
    RecordLoad state_ = RecordLoad::ReadError;
    EnableHook hook_ = nullptr;
    void *hookCtx_ = nullptr;
};

} // namespace lc

#endif
