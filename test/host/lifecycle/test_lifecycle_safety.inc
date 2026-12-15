// Data ownership and recovery invariants (included at the end of test_lifecycle_review.inc).
// Refusals are checked by their bytes, not only their status: flash (the record included) and the
// card stay exactly as they were.
//   - owned data keeps its owner through every recovery;
//   - it is overwritten only after a capture past the barrier;
//   - a target that may have run never has its data redone;
//   - removing old copies is refused before the card is touched.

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

// The switch from beforeTheLastStep with `c`, its last step run with Launcher's pre-enable hook
// failing: Enabling recorded, the image held (magic never programmed), bravo never started.
static World heldAtEnabling(Choice c, std::vector<uint8_t> &chosen) {
    World w = beforeTheLastStep(c, chosen);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        e.onEnable([](const char *, void *) { return false; }, nullptr);
        const Status s = c == Choice::Fresh ? e.resume() : e.beginSwitch({"bravo", Choice::Restore, 0});
        CHECK(s == Status::PrepareFailed);
    }
    w.reboot();
    CHECK(recordOf(w).op.phase == Phase::Enabling && w.head() == 0xFF && w.data() == chosen);
    return w;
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

// A slot that no longer holds the data's recorded owner (another app written outside the record):
// freeing it is refused like save and switch, with nothing changed, so another app's data is never
// captured as the owner's newest copy. Once the slot holds the owner again, freeing it works.
static void test_freeing_a_slot_holding_another_app_is_refused() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    saveNow(w);
    w.reboot();
    const std::vector<uint8_t> alphaSlot(w.flash.mem.begin() + kApp, w.flash.mem.begin() + kApp + kAppSize);
    w.installRaw("bravo");
    w.setData(pattern(777, kDataSize));
    const Snapshot snap(w);
    CHECK(discardNow(w) == Status::OwnerUnknown);
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::OwnerUnknown);
    CHECK(snap.same(w));
    std::copy(alphaSlot.begin(), alphaSlot.end(), w.flash.mem.begin() + kApp); // the owner's image back
    CHECK(discardNow(w) == Status::Ok);
    CHECK(dataOwnedBy(w, "alpha") && !launchable(w));
}

// Freeing the slot of a Fresh or Restore switch held in Enabling, its magic never programmed: the
// target never ran, so its data is the switch's own and is freed. The target's latest mark stays
// on its saved state, and no copy of the chosen data is taken. A held Keep switch's data is the
// app's live data and keeps its owner.
static void test_freeing_a_switch_that_never_started_its_target_frees_only_its_own_data() {
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        std::vector<uint8_t> chosen;
        World w = heldAtEnabling(c, chosen);
        const std::vector<uint8_t> saved = c == Choice::Restore ? chosen : std::vector<uint8_t>{};
        CHECK(discardNow(w) == Status::Ok);
        const Record r = recordOf(w);
        CHECK(!r.pending() && r.data.state == DataState::Empty && r.slot.state == SlotState::Empty);
        const auto files = w.sd.files;
        CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
        CHECK(w.sd.files == files);
        if (c == Choice::Restore) {
            w.reboot();
            CHECK(switchTo(w, "bravo", Choice::Restore) == Status::Ok); // its latest copy
            CHECK(w.data() == saved && launchable(w));
        }
    }
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::vector<uint8_t> newest = w.latest["alpha"];
    w.reboot();
    w.addPackage("alpha", 0x2200, "alpha-lfs-1");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        e.onEnable([](const char *, void *) { return false; }, nullptr);
        CHECK(e.beginSwitch({"alpha", Choice::Keep, 0}) == Status::PrepareFailed);
    }
    CHECK(recordOf(w).op.phase == Phase::Enabling && w.head() == 0xFF);
    CHECK(discardNow(w) == Status::Ok);
    CHECK(dataOwnedBy(w, "alpha") && w.data() == newest);
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.sdHasCopy("alpha", newest));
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

// ---------------------------------------------------------------- a target that may have run

// The World's SHA-256 with exactly its n-th finish() after arming failing (`persistent`: that one
// and every later one), as a transient PSA or heap failure on the device would.
struct FailingHasher : Hasher {
    Sha256 &h;
    long n;
    bool persistent;
    bool armed = false;
    long calls = 0, failed = 0;
    FailingHasher(Sha256 &inner, long nth, bool fromThenOn) : h(inner), n(nth), persistent(fromThenOn) {}
    void begin() override { h.begin(); }
    void update(const uint8_t *d, size_t len) override { h.update(d, len); }
    bool finish(Digest &out) override {
        const bool ok = h.finish(out);
        if (!armed) return ok;
        const long i = calls++;
        if (i == n || (persistent && i > n)) {
            ++failed;
            std::memset(out.b, 0, sizeof out.b);
            return false;
        }
        return ok;
    }
};

static Status resumeWithHashFault(World &w, long n, bool persistent, long *failed = nullptr) {
    FailingHasher h(w.hasher, n, persistent);
    Engine e(w.flash, w.sd, h, w.check, w.layout, w.session, w.powerOn);
    e.load();
    h.armed = true;
    const Status s = e.resume();
    if (failed) *failed = h.failed;
    return s;
}

static bool touchesData(uint32_t a, size_t n) { return a < kData + kDataSize && a + n > kData; }

// One failed read or hash at any point of Resume (or every one from that point on) never erases
// (Fresh) or rolls back (Restore) the data the target wrote: Resume finishes on the target's own
// data, or stops with it unchanged and finishes once the fault is gone.
static void test_a_failed_hash_after_the_target_ran_never_redoes_its_data() {
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        World base;
        std::vector<uint8_t> chosen;
        CHECK(enablingWithTheMagicSet(base, c, chosen));
        const std::vector<uint8_t> newer = targetRuns(base, 4242);
        long positions = 0;
        for (int persistent = 0; persistent <= 1; ++persistent)
            for (long n = 0;; ++n) {
                World w = base;
                bool dataWritten = false;
                w.flash.onWrite = [&](uint32_t a, size_t len) {
                    dataWritten = dataWritten || touchesData(a, len);
                };
                long failed = 0;
                const Status s = resumeWithHashFault(w, n, persistent != 0, &failed);
                w.flash.onWrite = nullptr;
                if (!failed) break; // the fault was never reached: every position is covered
                ++positions;
                CHECK(!dataWritten);
                CHECK(w.data() == newer);
                const Record r = recordOf(w);
                CHECK(r.op.phase == Phase::Enabling || !r.pending());
                if (!r.pending()) CHECK(s == Status::Ok && launchable(w) && w.slotApp() == "bravo");
                if (r.pending()) {
                    CHECK(s != Status::Ok && !launchable(w));
                    CHECK(resumeNow(w) == Status::Ok); // the fault is gone
                }
                CHECK(w.data() == newer && launchable(w) && w.slotApp() == "bravo");
            }
        CHECK(positions >= 2);
    }
}

// A read that fails throughout leaves everything, flash and card, as it was.
static void test_unreadable_flash_after_the_target_ran_changes_nothing() {
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        World w;
        std::vector<uint8_t> chosen;
        CHECK(enablingWithTheMagicSet(w, c, chosen));
        targetRuns(w, 4343);
        const Snapshot snap(w);
        Status s;
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            w.flash.failReads = true;
            s = e.resume();
            w.flash.failReads = false;
        }
        CHECK(s == Status::FlashError);
        CHECK(snap.same(w));
    }
}

// The World's flash with the reads `fails` picks failing, the rest of the flash readable.
struct ReadsFail : Flash {
    FakeFlash &f;
    std::function<bool(uint32_t, size_t)> fails;
    ReadsFail(FakeFlash &inner, std::function<bool(uint32_t, size_t)> which) : f(inner), fails(which) {}
    bool read(uint32_t a, void *b, size_t n) override { return !fails(a, n) && f.read(a, b, n); }
    bool erase(uint32_t a, uint32_t n) override { return f.erase(a, n); }
    bool program(uint32_t a, const void *b, size_t n) override { return f.program(a, b, n); }
};

// Data that can't be read, or an image head that can't be read, is no evidence of anything: the
// switch stops as a read error (FlashError, not TargetMayHaveRun) and nothing is written, whether
// or not the target has been enabled; it finishes once the flash reads again. (A target that ran
// and verifies as bootable finishes without reading its data, so here the bootloader's check
// fails until then.)
static void test_a_failed_read_while_enabling_changes_nothing() {
    const std::vector<std::function<bool(uint32_t, size_t)>> unreadable = {
        [](uint32_t a, size_t n) { return touchesData(a, n); },
        [](uint32_t a, size_t n) { return a == kApp && n == 1; }, // the magic byte alone
    };
    for (const auto &fails : unreadable)
        for (int ran = 0; ran <= 1; ++ran)
            for (Choice c : {Choice::Fresh, Choice::Restore}) {
                World w;
                std::vector<uint8_t> want;
                if (ran) {
                    CHECK(enablingWithTheMagicSet(w, c, want));
                    want = targetRuns(w, uint32_t(9393 + int(c)));
                    w.check.fail = true;
                } else {
                    w = heldAtEnabling(c, want); // the image held, never enabled
                }
                const Snapshot snap(w);
                Status s;
                {
                    ReadsFail flash(w.flash, fails);
                    Engine e(flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                    e.load();
                    s = e.resume();
                }
                CHECK(s == Status::FlashError);
                CHECK(snap.same(w));
                w.check.fail = false;
                CHECK(resumeNow(w) == Status::Ok);
                CHECK(w.data() == want && launchable(w) && w.slotApp() == "bravo");
            }
}

// A held target whose data changed before it was enabled (its magic never complete: 0xFF, or a
// torn enable with every bit of 0xE9 still set) never ran, so its data is written again: every cut
// in that step, and a failed record write, resume to the chosen data, never to a stop that keeps
// the changed data as the target's.
static void test_a_never_enabled_target_with_changed_data_is_written_again_at_any_cut() {
    long cuts = 0;
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        std::vector<uint8_t> chosen;
        const World held = heldAtEnabling(c, chosen);
        for (uint8_t head : {0xFF, 0xEB, 0xED, 0xEF, 0xF9, 0xFB, 0xFD}) {
            World base = held;
            base.flash.mem[kApp] = head;
            base.flash.mem[kData + 5] ^= 0x5A; // changed outside the engine
            const std::vector<uint8_t> changed = base.data();
            auto finishes = [&](World &w, Status s) {
                for (int i = 0; i < 6 && recordOf(w).pending(); ++i) {
                    CHECK(s != Status::TargetMayHaveRun);
                    if (s == Status::TargetMayHaveRun) return;
                    w.reboot();
                    s = resumeNow(w);
                }
                CHECK(!recordOf(w).pending() && launchable(w) && w.slotApp() == "bravo");
                CHECK(w.data() == chosen && !w.sdHasCopy("bravo", changed));
            };
            for (long k = 0;; ++k) {
                World w = base;
                if (!cutDuring(k, [&] { resumeNow(w); })) {
                    finishes(w, Status::Ok);
                    break;
                }
                ++cuts;
                w.reboot();
                finishes(w, resumeNow(w));
            }
            World w = base;
            w.flash.failProgram = [](uint32_t a, size_t) { return a >= kRec && a < kRec + kRecSize; };
            const Status f = resumeNow(w);
            w.flash.failProgram = nullptr;
            CHECK(f == Status::RecordWriteFailed && w.head() == head);
            finishes(w, resumeNow(w));
        }
    }
    CHECK(cuts > 0);
}

// An image that no longer verifies with the magic set (a cell that decayed after the target ran):
// it is disabled so it can't start, the target's data stays as it is, and Resume keeps saying why.
// Freeing the slot keeps the data as the target's; a switch to it with Keep finishes on it.
static void test_an_unverified_image_after_the_target_ran_is_disabled_and_its_data_kept() {
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        World w;
        std::vector<uint8_t> chosen;
        CHECK(enablingWithTheMagicSet(w, c, chosen));
        const std::vector<uint8_t> newer = targetRuns(w, 5151);
        w.flash.mem[kApp + 0x800] ^= 0x01;
        CHECK(resumeNow(w) == Status::TargetMayHaveRun);
        CHECK(w.head() == 0x00 && !launchable(w));
        CHECK(w.data() == newer);
        CHECK(recordOf(w).op.phase == Phase::Enabling);
        const Snapshot snap(w);
        CHECK(resumeNow(w) == Status::TargetMayHaveRun);
        CHECK(snap.same(w));
        const std::vector<PendingAction> acts = pendingActions(recordOf(w), true);
        CHECK(hasAction(acts, PendingAction::Discard) && !hasAction(acts, PendingAction::Fresh));
        CHECK(!hasAction(acts, PendingAction::OtherCopy) && !hasAction(acts, PendingAction::Abort));
        CHECK(discardNow(w) == Status::Ok);
        const Record r = recordOf(w);
        CHECK(!r.pending() && r.slot.state == SlotState::Empty && dataOwnedBy(w, "bravo"));
        CHECK(w.data() == newer);
        CHECK(offersChoice(switchOptions(r, "bravo", {}), Choice::Keep));
        CHECK(switchTo(w, "bravo", Choice::Keep) == Status::Ok);
        CHECK(w.data() == newer && launchable(w) && w.slotApp() == "bravo");
    }
}

// Another app's complete image with the magic (the bootloader would start it) is never taken as
// the target: finishing needs the target's digest as well as the bootloader's check. Over the
// chosen data it is rewritten from the package; over data the target may have written it is
// disabled and the switch stops.
static void test_another_apps_image_with_the_magic_is_never_taken_as_the_target() {
    for (int ran = 0; ran <= 1; ++ran) {
        World w;
        std::vector<uint8_t> chosen;
        CHECK(enablingWithTheMagicSet(w, Choice::Fresh, chosen));
        const std::vector<uint8_t> want = ran ? targetRuns(w, 9191) : chosen;
        w.installRaw("alpha");
        CHECK(w.slotApp() == "alpha" && w.head() == 0xE9);
        const Status s = resumeNow(w);
        CHECK(w.slotApp() != "alpha" || w.head() != 0xE9);
        CHECK(w.data() == want);
        if (ran) CHECK(s == Status::TargetMayHaveRun && w.head() == 0x00 && !launchable(w));
        else CHECK(s == Status::Ok && w.slotApp() == "bravo" && launchable(w));
    }
}

// The verified target failing the bootloader's own check after it ran (a transient failure, or
// one that stays): nothing is written, and a later Resume checks it again.
static void test_a_verified_target_failing_its_check_after_it_ran_is_left_as_it_is() {
    World w;
    std::vector<uint8_t> chosen;
    CHECK(enablingWithTheMagicSet(w, Choice::Fresh, chosen));
    const std::vector<uint8_t> newer = targetRuns(w, 9292);
    w.check.fail = true;
    const Snapshot snap(w);
    CHECK(resumeNow(w) == Status::TargetMayHaveRun);
    CHECK(snap.same(w) && !launchable(w));
    w.check.fail = false;
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.data() == newer && launchable(w) && w.slotApp() == "bravo");
}

// A discard cut after it disabled the slot leaves Enabling over a disabled image: the target may
// have run before, so Resume changes nothing, and finishing the discard keeps the target's data.
static void test_a_cut_discard_after_the_target_ran_never_redoes_its_data() {
    World base;
    std::vector<uint8_t> chosen;
    CHECK(enablingWithTheMagicSet(base, Choice::Fresh, chosen));
    const std::vector<uint8_t> newer = targetRuns(base, 6161);
    long reached = 0;
    for (long k = 0;; ++k) {
        World t = base;
        if (!cutDuring(k, [&] { discardNow(t); })) break;
        t.reboot();
        if (recordOf(t).op.phase != Phase::Enabling || t.head() != 0x00) continue;
        ++reached;
        const Snapshot snap(t);
        CHECK(resumeNow(t) == Status::TargetMayHaveRun);
        CHECK(snap.same(t));
        CHECK(discardNow(t) == Status::Ok);
        CHECK(!recordOf(t).pending() && dataOwnedBy(t, "bravo") && t.data() == newer);
    }
    CHECK(reached > 0);
}

// Every cut in the step that enables the target; where the target was left bootable it runs
// (a software reset) and writes its data. Then Resume, with no fault and with one failed hash at
// each of its first hashes: the target's data is never erased or rolled back, and every switch
// ends launchable on the target, with its own data if it ran and the chosen data otherwise
// (stopped switches finish by freeing the slot and switching to the target with Keep).
static void test_every_cut_while_enabling_then_a_target_run_keeps_its_data() {
    for (Choice c : {Choice::Fresh, Choice::Restore}) {
        std::vector<uint8_t> chosen;
        const World base = beforeTheLastStep(c, chosen);
        long cuts = 0, ran = 0, stopped = 0;
        for (long k = 0;; ++k) {
            World t = base;
            if (!cutDuring(k, [&] { lastStep(t, c); })) break;
            ++cuts;
            t.reboot();
            // A Restore switch cut before it was recorded: nothing begun.
            if (!recordOf(t).pending() && c == Choice::Restore && t.slotApp() != "bravo") continue;
            const bool mayRun = recordOf(t).pending() && gateOf(t, "bravo") == Engine::Gate::Enabled;
            std::vector<uint8_t> want = chosen;
            if (mayRun) {
                want = targetRuns(t, uint32_t(7000 + k));
                ++ran;
                // Not verified bootable now (the check fails): a stop, with nothing written.
                World v = t;
                v.check.fail = true;
                const Snapshot snap(v);
                CHECK(resumeNow(v) == Status::TargetMayHaveRun && snap.same(v));
                ++stopped;
            }
            for (long n = -1; n < 3; ++n) {
                World u = t;
                Status s = recordOf(u).pending() ? (n < 0 ? resumeNow(u) : resumeWithHashFault(u, n, false))
                                                 : Status::Ok;
                if (mayRun) {
                    CHECK(u.data() == want);
                    CHECK(recordOf(u).op.phase != Phase::Writing);
                }
                for (int i = 0; i < 4 && recordOf(u).pending() && s != Status::TargetMayHaveRun; ++i) {
                    if (s == Status::NeedsReboot) u.reboot();
                    s = resumeNow(u);
                }
                if (s == Status::TargetMayHaveRun) {
                    ++stopped;
                    CHECK(mayRun);
                    CHECK(discardNow(u) == Status::Ok);
                    CHECK(switchTo(u, "bravo", Choice::Keep) == Status::Ok);
                }
                CHECK(!recordOf(u).pending() && launchable(u) && u.slotApp() == "bravo");
                CHECK(u.data() == want);
                CHECK(othersUntouched(u));
            }
        }
        CHECK(cuts > 0 && ran > 0);
        std::printf("    %s: %ld cuts, %ld left the target bootable, %ld stops\n",
                    c == Choice::Fresh ? "fresh" : "restore", cuts, ran, stopped);
    }
}

// ---------------------------------------------------------------- removing old copies is off

// Cards whose copies this record can't vouch for. Whatever the card holds, prune reads and
// removes nothing and asks nothing.
static void test_prune_is_refused_before_it_touches_the_card() {
    struct Case {
        const char *name;
        std::function<void(World &)> build;
    };
    auto saves = [](World &w, const char *app, int n, bool powerCycles) {
        for (int i = 0; i < n; ++i) {
            w.run(app, uint32_t(10 + i));
            saveNow(w);
            if (powerCycles) w.reboot();
        }
    };
    const std::vector<Case> cases = {
        {"another record's latest copy",
         [](World &a) {
             adopt(a, "alpha");
             a.run("alpha", 2);
             saveNow(a);
             World b;
             b.sd = a.sd;
             adopt(b, "alpha");
             b.run("alpha", 3);
             CHECK(switchTo(b, "bravo", Choice::Fresh) == Status::Ok); // b's alpha: only its copy
             a.sd = b.sd;
             a.run("alpha", 4);
             saveNow(a);
             a.run("alpha", 5);
             saveNow(a);
         }},
        {"an older lineage's copies",
         [saves](World &w) {
             World old;
             adopt(old, "alpha");
             saves(old, "alpha", 3, true);
             w.sd = old.sd;
             adopt(w, "alpha");
             saves(w, "alpha", 1, true);
         }},
        {"a mark this record dropped",
         [saves](World &w) {
             for (int i = 0; i < 9; ++i) w.addPackage("app" + std::to_string(i), 0x1100 + i, "fmt");
             w.initial = w.flash.mem;
             adopt(w, "alpha");
             saves(w, "alpha", 3, true);
             for (int i = 0; i < 9; ++i) {
                 const std::string app = "app" + std::to_string(i);
                 CHECK(switchTo(w, app.c_str(), Choice::Fresh) == Status::Ok);
                 w.latest[app] = blank();
                 w.run(app, 1);
             }
         }},
        {"a corrupt sidecar",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 3, true);
             w.sd.files[genFile("alpha", 1, ".json")] = {'{'};
         }},
        {"a missing sidecar",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 3, true);
             w.sd.files.erase(genFile("alpha", 1, ".json"));
         }},
        {"copies of this boot",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 1, true);
             saves(w, "alpha", 3, false);
         }},
        {"a listing that fails",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 4, true);
             w.sd.failList = [](const std::string &) { return true; };
         }},
        {"a copy that can't be read",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 4, true);
             w.sd.failRead = [](const std::string &p) {
                 return p.size() > 4 && p.substr(p.size() - 4) == ".bin";
             };
         }},
        {"a pulled card that still reads as present",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 4, true);
             w.sd.inserted = false;
             w.sd.stickyMount = true;
         }},
        {"an operation pending",
         [saves](World &w) {
             adopt(w, "alpha");
             saves(w, "alpha", 4, true);
             w.run("alpha", 99);
             Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
             e.load();
             CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
         }},
    };
    for (const Case &c : cases) {
        World w;
        c.build(w);
        const Snapshot snap(w);
        long removes = 0, reads = 0, listings = 0;
        auto failRemove = w.sd.failRemove;
        auto failRead = w.sd.failRead;
        auto failList = w.sd.failList;
        w.sd.failRemove = [&](const std::string &p) {
            ++removes;
            return failRemove ? failRemove(p) : false;
        };
        w.sd.failRead = [&](const std::string &p) {
            ++reads;
            return failRead ? failRead(p) : false;
        };
        w.sd.failList = [&](const std::string &p) {
            ++listings;
            return failList ? failList(p) : false;
        };
        const int before = g_failures;
        for (size_t keep : {size_t(1), size_t(2), size_t(100)}) {
            Asked a;
            a.answer = true;
            std::vector<PrunePlan> plans(1);
            Status s;
            {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                e.load();
                reads = listings = 0; // what the engine itself reads from here on
                s = e.prune(appIds({"alpha", "bravo", "app0"}), keep, ask, &a, plans);
            }
            CHECK(s == Status::PruneUnavailable);
            CHECK(a.calls == 0 && plans.empty());
            CHECK(reads == 0 && listings == 0);
        }
        CHECK(removes == 0);
        CHECK(snap.same(w));
        if (g_failures != before) std::fprintf(stderr, "    (case: %s)\n", c.name);
    }
    World w;
    std::vector<PrunePlan> plans;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.prune(appIds({"alpha"}), 2, nullptr, nullptr, plans) == Status::BadRequest);
    CHECK(std::strlen(statusText(Status::PruneUnavailable)) > 0);
}

#define LC_SAFETY_TESTS                                                                                      \
    T(test_a_stuck_keep_switch_never_gives_its_data_away),                                                   \
        T(test_a_keep_switch_stuck_on_a_missing_package_or_card_keeps_its_data),                             \
        T(test_every_cut_while_freeing_a_stuck_keep_switch_keeps_its_data),                                  \
        T(test_a_failed_record_write_while_freeing_keeps_the_switch_recorded),                               \
        T(test_freeing_a_stuck_fresh_switch_frees_only_its_partial_data),                                    \
        T(test_freeing_a_stuck_restore_switch_never_keeps_torn_data),                                        \
        T(test_freeing_a_slot_holding_another_app_is_refused),                                               \
        T(test_freeing_a_switch_that_never_started_its_target_frees_only_its_own_data),                      \
        T(test_freeing_the_slot_after_the_target_ran_keeps_the_targets_data),                                \
        T(test_save_then_free_then_switch_still_waits_for_the_barrier),                                      \
        T(test_a_reboot_without_a_power_cycle_after_a_save_is_not_the_barrier),                              \
        T(test_a_save_past_the_barrier_is_reused_after_freeing_the_slot),                                    \
        T(test_a_copy_that_cant_be_checked_at_the_barrier_is_never_taken_as_saved),                          \
        T(test_a_failed_hash_after_the_target_ran_never_redoes_its_data),                                    \
        T(test_unreadable_flash_after_the_target_ran_changes_nothing),                                       \
        T(test_a_failed_read_while_enabling_changes_nothing),                                                \
        T(test_a_never_enabled_target_with_changed_data_is_written_again_at_any_cut),                        \
        T(test_an_unverified_image_after_the_target_ran_is_disabled_and_its_data_kept),                      \
        T(test_another_apps_image_with_the_magic_is_never_taken_as_the_target),                              \
        T(test_a_verified_target_failing_its_check_after_it_ran_is_left_as_it_is),                           \
        T(test_a_cut_discard_after_the_target_ran_never_redoes_its_data),                                    \
        T(test_every_cut_while_enabling_then_a_target_run_keeps_its_data),                                   \
        T(test_prune_is_refused_before_it_touches_the_card),
