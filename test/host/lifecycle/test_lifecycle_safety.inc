// Data ownership and recovery invariants (included at the end of test_lifecycle_review.inc).
// Refusals are checked by their bytes, not only their status: flash (the record included) and the
// card stay exactly as they were.
//   - owned data keeps its owner through every recovery;
//   - it is overwritten only after a capture past the barrier.

// Everything a refusal must leave as it was.
struct Snapshot {
    std::vector<uint8_t> flash;
    std::map<std::string, std::vector<uint8_t>> files;
    std::set<std::string> dirs;
    explicit Snapshot(const World &w) : flash(w.flash.mem), files(w.sd.files), dirs(w.sd.dirs) {}
    bool same(const World &w) const {
        return flash == w.flash.mem && files == w.sd.files && dirs == w.sd.dirs;
    }
};

static Status discardNow(World &w) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.discard();
}

static bool hasAction(const std::vector<PendingAction> &v, PendingAction a) {
    for (PendingAction x : v)
        if (x == a) return true;
    return false;
}

static bool offersChoice(const std::vector<SwitchOption> &v, Choice c) {
    for (const SwitchOption &o : v)
        if (o.choice == c) return true;
    return false;
}

static bool dataOwnedBy(World &w, const char *app) {
    const Record r = recordOf(w);
    return r.data.state == DataState::Owned && r.data.owner.equals(app);
}

// ---------------------------------------------------------------- shared steps

// The step that finishes a switch to bravo with `c`, from a world where it is about to run: a
// Fresh switch resumes after its barrier; a Restore switch (bravo's saved copy, alpha's data
// already saved past the barrier) runs from its beginning, with no barrier to wait for.
// `chosen` receives the data bravo is to start on.
static World beforeTheLastStep(Choice c, std::vector<uint8_t> &chosen) {
    World w;
    adopt(w, "alpha");
    if (c == Choice::Fresh) {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        w.reboot();
        chosen = blank();
        return w;
    }
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    chosen = w.latest["bravo"];
    saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok); // bravo's data captured
    w.reboot();
    return w;
}

static Status lastStep(World &w, Choice c) {
    if (c == Choice::Fresh) return resumeNow(w);
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.beginSwitch({"bravo", Choice::Restore, 0});
}

// A cut after bravo's magic is programmed and before the operation is cleared: Enabling recorded
// and the slot bootable (the bootloader's check passes).
static bool enablingWithTheMagicSet(World &out, Choice c, std::vector<uint8_t> &chosen) {
    const World base = beforeTheLastStep(c, chosen);
    for (long k = 0;; ++k) {
        World t = base;
        if (!cutDuring(k, [&] { lastStep(t, c); })) return false;
        t.reboot();
        if (recordOf(t).op.phase == Phase::Enabling && t.head() == 0xE9 &&
            gateOf(t, "bravo") == Engine::Gate::Enabled) {
            out = t;
            return true;
        }
    }
}

// A software reset boots the enabled slot (otadata still selects it) and the target writes its
// data; then the owner power-cycles into Launcher, where the switch is still pending.
static std::vector<uint8_t> targetRuns(World &w, uint32_t seed) {
    CHECK(gateOf(w, "bravo") == Engine::Gate::Enabled);
    w.reboot(false, false);
    const std::vector<uint8_t> newer = pattern(seed, kDataSize);
    w.setData(newer);
    w.reboot();
    return newer;
}

// ---------------------------------------------------------------- freeing the slot

// alpha owns its data and has run since its last save; an update of alpha (same id and state
// format) is switched in with Keep and can't be finished: the bootloader never accepts the new
// image. Returns alpha's newest data, which no copy holds.
static std::vector<uint8_t> stuckKeepSwitch(World &w) {
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::vector<uint8_t> newest = w.latest["alpha"];
    w.reboot();
    w.addPackage("alpha", 0x2200, "alpha-lfs-1");
    w.check.fail = true;
    CHECK(switchTo(w, "alpha", Choice::Keep) == Status::VerifyFailed);
    const Record r = recordOf(w);
    CHECK(r.op.phase == Phase::Writing && r.op.choice == Choice::Keep);
    return newest;
}

// The recovery screen offers nothing that gives the data up, the engine refuses it, and freeing
// the slot keeps the data as alpha's: the next switch captures it under the barrier first.
static void test_a_stuck_keep_switch_never_gives_its_data_away() {
    World w;
    const std::vector<uint8_t> newest = stuckKeepSwitch(w);
    const std::vector<PendingAction> acts = pendingActions(recordOf(w), true);
    CHECK(!hasAction(acts, PendingAction::OtherCopy) && !hasAction(acts, PendingAction::Fresh));
    CHECK(hasAction(acts, PendingAction::Resume) && hasAction(acts, PendingAction::Discard));
    const Snapshot snap(w);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.recover(Choice::Fresh, 0) == Status::DataNotSaved);
        CHECK(e.recover(Choice::Restore, 1) == Status::DataNotSaved);
    }
    CHECK(snap.same(w));
    CHECK(discardNow(w) == Status::Ok);
    Record r = recordOf(w);
    CHECK(!r.pending() && r.slot.state == SlotState::Empty && dataOwnedBy(w, "alpha"));
    CHECK(r.data.format.equals("alpha-lfs-1"));
    CHECK(w.data() == newest && w.head() != 0xE9 && !launchable(w));
    CHECK(offersChoice(switchOptions(r, "alpha", {}), Choice::Keep));
    {
        uint32_t gen = 0;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.save(gen) == Status::OwnerUnknown); // nothing in the slot vouches for the data
    }
    w.check.fail = false;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    CHECK(w.data() == newest);
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.sdHasCopy("alpha", newest));
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.data() == newest && launchable(w));
}

// A Keep switch stuck because its package left the card, or the card itself: freeing the slot
// needs neither, and keeps the data.
static void test_a_keep_switch_stuck_on_a_missing_package_or_card_keeps_its_data() {
    for (int pulled = 0; pulled <= 1; ++pulled) {
        World base;
        adopt(base, "alpha");
        base.run("alpha", 2);
        const std::vector<uint8_t> newest = base.latest["alpha"];
        base.reboot();
        base.addPackage("alpha", 0x2200, "alpha-lfs-1");
        World w;
        bool reached = false;
        for (long k = 0; !reached; ++k) {
            World t = base;
            if (!cutDuring(k, [&] {
                    Engine e(t.flash, t.sd, t.hasher, t.check, t.layout, t.session, t.powerOn);
                    e.load();
                    e.beginSwitch({"alpha", Choice::Keep, 0});
                }))
                break;
            t.reboot();
            if (recordOf(t).op.phase == Phase::Writing && gateOf(t, "alpha") != Engine::Gate::Pending) {
                w = t;
                reached = true;
            }
        }
        CHECK(reached);
        if (pulled) w.sd.inserted = false;
        else w.sd.files.erase("/lc/pkg/alpha/manifest.json");
        CHECK(resumeNow(w) != Status::Ok);
        CHECK(w.data() == newest);
        CHECK(discardNow(w) == Status::Ok);
        CHECK(!recordOf(w).pending() && dataOwnedBy(w, "alpha") && w.data() == newest);
        w.sd.inserted = true;
        w.putPackage(w.pkgs["alpha"], manifestJson(w.pkgs["alpha"]));
        CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
        CHECK(w.sdHasCopy("alpha", newest));
    }
}

// Every cut while freeing the slot of a stuck Keep switch: the data and its owner survive, and
// the next switch captures it.
static void test_every_cut_while_freeing_a_stuck_keep_switch_keeps_its_data() {
    World base;
    const std::vector<uint8_t> newest = stuckKeepSwitch(base);
    long cuts = 0;
    for (long k = 0;; ++k) {
        World w = base;
        if (!cutDuring(k, [&] { discardNow(w); })) break;
        ++cuts;
        w.reboot();
        CHECK(w.data() == newest && dataOwnedBy(w, "alpha"));
        if (recordOf(w).pending()) CHECK(discardNow(w) == Status::Ok);
        CHECK(!recordOf(w).pending() && dataOwnedBy(w, "alpha"));
        w.check.fail = false;
        CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
        CHECK(w.sdHasCopy("alpha", newest));
    }
    CHECK(cuts > 0);
}

// The record write that frees the slot fails: the switch stays recorded, the data alpha's.
static void test_a_failed_record_write_while_freeing_keeps_the_switch_recorded() {
    World w;
    const std::vector<uint8_t> newest = stuckKeepSwitch(w);
    w.flash.failProgram = [](uint32_t a, size_t) { return a >= kRec && a < kRec + kRecSize; };
    CHECK(discardNow(w) == Status::RecordWriteFailed);
    w.flash.failProgram = nullptr;
    const Record r = recordOf(w);
    CHECK(r.pending() && r.op.choice == Choice::Keep && dataOwnedBy(w, "alpha"));
    CHECK(w.data() == newest);
    CHECK(discardNow(w) == Status::Ok);
    CHECK(dataOwnedBy(w, "alpha") && w.data() == newest);
}

// Freeing the slot of a stuck Fresh switch frees the target's partly written data (it is nobody's
// state: the target never ran), and the next switch needs no capture of it.
static void test_freeing_a_stuck_fresh_switch_frees_only_its_partial_data() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::vector<uint8_t> alphas = w.latest["alpha"];
    w.reboot();
    w.check.fail = true;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::VerifyFailed);
    CHECK(recordOf(w).op.phase == Phase::Writing && w.sdHasCopy("alpha", alphas));
    CHECK(discardNow(w) == Status::Ok);
    const Record r = recordOf(w);
    CHECK(!r.pending() && r.data.state == DataState::Empty && r.slot.state == SlotState::Empty);
    CHECK(!offersChoice(switchOptions(r, "bravo", {}), Choice::Keep));
    w.check.fail = false;
    const auto files = w.sd.files;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.sd.files == files && w.data() == blank() && launchable(w));
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.data() == alphas && launchable(w));
}

// A Restore switch whose enable failed, its data then torn while Writing rewrote it: freeing the
// slot frees the torn data. It is never captured as the target's newest copy, and the target's
// latest mark still names its saved copy.
static void test_freeing_a_stuck_restore_switch_never_keeps_torn_data() {
    std::vector<uint8_t> saved;
    World w = beforeTheLastStep(Choice::Restore, saved);
    auto markOf = [](const Record &r, const char *app) {
        for (const LatestMark &m : r.marks)
            if (m.app.equals(app)) return m.gen.gen;
        return uint32_t(0);
    };
    const uint32_t mark = markOf(recordOf(w), "bravo");
    CHECK(mark != 0);
    w.check.fail = true;
    CHECK(lastStep(w, Choice::Restore) == Status::VerifyFailed);
    CHECK(recordOf(w).op.phase == Phase::Writing && w.data() == saved);
    w.flash.mem[kData + 0x123] ^= 0x5A; // a rewrite cut part way
    CHECK(discardNow(w) == Status::Ok);
    const Record r = recordOf(w);
    CHECK(!r.pending() && r.data.state == DataState::Empty);
    w.check.fail = false;
    const auto files = w.sd.files;
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.sd.files == files && markOf(recordOf(w), "bravo") == mark);
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::Ok);
    CHECK(w.data() == saved && launchable(w));
}

// Freeing the slot of a switch whose target may have run keeps the target's data as its own.
static void test_freeing_the_slot_after_the_target_ran_keeps_the_targets_data() {
    World w;
    std::vector<uint8_t> chosen;
    CHECK(enablingWithTheMagicSet(w, Choice::Fresh, chosen));
    const std::vector<uint8_t> newer = targetRuns(w, 8181);
    CHECK(discardNow(w) == Status::Ok);
    CHECK(dataOwnedBy(w, "bravo") && w.data() == newer);
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.sdHasCopy("bravo", newer));
    CHECK(w.data() == w.latest["alpha"] && launchable(w));
}

// ---------------------------------------------------------------- save, free, switch

// "Save" says Done in the boot it wrote the copy; freeing the slot afterwards doesn't let a switch
// overwrite the data before the copy has passed the barrier. With the card losing that boot's
// writes at the power cycle, the copy is taken again.
static void test_save_then_free_then_switch_still_waits_for_the_barrier() {
    for (int revert = 0; revert <= 1; ++revert) {
        World w;
        adopt(w, "alpha");
        w.run("alpha", 2);
        const std::vector<uint8_t> newest = w.latest["alpha"];
        const uint32_t g = saveNow(w);
        CHECK(discardNow(w) == Status::Ok);
        CHECK(dataOwnedBy(w, "alpha"));
        Status s;
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            s = e.beginSwitch({"bravo", Choice::Fresh, 0});
        }
        CHECK(s == Status::NeedsReboot);
        CHECK(w.data() == newest);
        w.reboot(revert != 0);
        for (int i = 0; i < 4 && (s = resumeNow(w)) == Status::NeedsReboot; ++i) w.reboot();
        CHECK(s == Status::Ok && w.slotApp() == "bravo");
        CHECK(w.sdHasCopy("alpha", newest));
        const GenRef *mark = nullptr;
        const Record r = recordOf(w);
        for (const LatestMark &m : r.marks)
            if (m.app.equals("alpha")) mark = &m.gen;
        CHECK(mark && (revert || mark->gen == g));
    }
}

// A reboot without a power cycle (a software reset, a deep-sleep wake) between the save and the
// switch is not the barrier either.
static void test_a_reboot_without_a_power_cycle_after_a_save_is_not_the_barrier() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::vector<uint8_t> newest = w.latest["alpha"];
    saveNow(w);
    w.reboot(false, false);
    CHECK(discardNow(w) == Status::Ok);
    Status s;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        s = e.beginSwitch({"bravo", Choice::Fresh, 0});
    }
    CHECK(s == Status::NeedsReboot);
    w.reboot(false, false);
    CHECK(resumeNow(w) == Status::NeedsReboot);
    CHECK(w.data() == newest);
    w.reboot(true); // the power cycle; the card keeps none of the writes since the last one
    for (int i = 0; i < 4 && (s = resumeNow(w)) == Status::NeedsReboot; ++i) w.reboot();
    CHECK(s == Status::Ok && w.sdHasCopy("alpha", newest));
}

// A save that passed the barrier is reused after freeing the slot: no new copy, no wait.
static void test_a_save_past_the_barrier_is_reused_after_freeing_the_slot() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::vector<uint8_t> newest = w.latest["alpha"];
    saveNow(w);
    w.reboot();
    CHECK(discardNow(w) == Status::Ok);
    const size_t files = w.sd.files.size();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::Ok);
    }
    CHECK(w.sd.files.size() == files && w.sdHasCopy("alpha", newest) && launchable(w));
}

// At the barrier the save's copy, or its sidecar, can't be read: the data is never overwritten on
// that evidence (it is captured again), and the switch finishes once the card reads again.
static void test_a_copy_that_cant_be_checked_at_the_barrier_is_never_taken_as_saved() {
    for (int mode = 0; mode < 2; ++mode) {
        World w;
        adopt(w, "alpha");
        w.run("alpha", 2);
        const std::vector<uint8_t> newest = w.latest["alpha"];
        const uint32_t g = saveNow(w);
        CHECK(discardNow(w) == Status::Ok);
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        }
        w.reboot();
        const std::string file = genFile("alpha", g, mode == 0 ? ".bin" : ".json");
        w.sd.failRead = [file](const std::string &p) { return p == file; };
        const Status s = resumeNow(w);
        CHECK(s != Status::Ok);
        CHECK(w.data() == newest);
        const Phase ph = recordOf(w).op.phase;
        CHECK(ph == Phase::Leaving || ph == Phase::Captured);
        w.sd.failRead = nullptr;
        Status t = Status::NeedsReboot;
        for (int i = 0; i < 4 && t != Status::Ok; ++i) {
            w.reboot();
            t = resumeNow(w);
        }
        CHECK(t == Status::Ok && w.sdHasCopy("alpha", newest));
    }
}

#define LC_SAFETY_TESTS                                                                                      \
    T(test_a_stuck_keep_switch_never_gives_its_data_away),                                                   \
        T(test_a_keep_switch_stuck_on_a_missing_package_or_card_keeps_its_data),                             \
        T(test_every_cut_while_freeing_a_stuck_keep_switch_keeps_its_data),                                  \
        T(test_a_failed_record_write_while_freeing_keeps_the_switch_recorded),                               \
        T(test_freeing_a_stuck_fresh_switch_frees_only_its_partial_data),                                    \
        T(test_freeing_a_stuck_restore_switch_never_keeps_torn_data),                                        \
        T(test_freeing_the_slot_after_the_target_ran_keeps_the_targets_data),                                \
        T(test_save_then_free_then_switch_still_waits_for_the_barrier),                                      \
        T(test_a_reboot_without_a_power_cycle_after_a_save_is_not_the_barrier),                              \
        T(test_a_save_past_the_barrier_is_reused_after_freeing_the_slot),                                    \
        T(test_a_copy_that_cant_be_checked_at_the_barrier_is_never_taken_as_saved),
