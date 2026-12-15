// Behaviour tests of the switching flows (included by test_lifecycle.cpp).

static uint32_t saveNow(World &w) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    uint32_t gen = 0;
    Status s = e.save(gen);
    CHECK(s == Status::Ok);
    return gen;
}

static Status resumeNow(World &w) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.resume();
}

static std::string genFile(const char *app, uint32_t gen, const char *ext) {
    char p[kPathMax];
    Library::genPath(p, app, gen, ext);
    return p;
}

// Removing old copies is off on the device (Engine::prune refuses). Its removal mechanics
// stay in the engine, unreachable from the device, so that re-enabling starts from reviewed code;
// these tests keep exercising them through this friend. Their planning protects only this
// record's marks: what they show is how removal behaves, not that the planning is safe.
namespace lc {
struct PruneMechanicsTest {
    static Status run(
        Engine &e, const std::vector<AppId> &apps, size_t keep, Engine::PruneAsk ask, void *ctx,
        std::vector<PrunePlan> &plans
    ) {
        return e.pruneUnchecked(apps, keep, ask, ctx, plans);
    }
};
} // namespace lc

// The owner's prune of one app, confirming whatever list it is shown; `removed` counts the items
// that went.
static bool confirmAll(const std::vector<PrunePlan> &, void *) { return true; }
static Status
pruneApp(Engine &e, const char *app, size_t keep, size_t &removed, std::vector<PrunePlan> *plans = nullptr) {
    std::vector<AppId> apps(1);
    apps[0].set(app);
    std::vector<PrunePlan> local;
    std::vector<PrunePlan> &out = plans ? *plans : local;
    Status s = PruneMechanicsTest::run(e, apps, keep, confirmAll, nullptr, out);
    removed = 0;
    for (const PrunePlan &p : out)
        for (const PruneItem &i : p.items) removed += i.result == PruneResult::Removed;
    return s;
}

// What the confirmation screen was handed, and the owner's answer.
struct Asked {
    int calls = 0;
    bool answer = false;
    std::vector<PrunePlan> shown;
    std::function<void()> meanwhile; // runs while the list is on screen
};
static bool ask(const std::vector<PrunePlan> &plans, void *ctx) {
    Asked *a = static_cast<Asked *>(ctx);
    ++a->calls;
    a->shown = plans;
    if (a->meanwhile) a->meanwhile();
    return a->answer;
}

static std::vector<AppId> appIds(std::initializer_list<const char *> names) {
    std::vector<AppId> out;
    for (const char *n : names) {
        AppId a;
        a.set(n);
        out.push_back(a);
    }
    return out;
}

static void test_blank_record_refuses_everything_but_setup() {
    World w;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    CHECK(e.load() == RecordLoad::Blank);
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::RecordBlank);
    uint32_t gen = 0;
    CHECK(e.save(gen) == Status::RecordBlank);
    CHECK(!e.launchAllowed());
    CHECK(w.flash.mem == w.initial);
}

static void test_adopt_requires_the_installed_image_to_be_that_package() {
    World w;
    CHECK(adopt(w, "bravo") == Status::ImageNotRecognised);
    CHECK(adopt(w, "nosuch") == Status::PackageMissing);
    CHECK(w.flash.mem == w.initial);
    CHECK(adopt(w, "alpha") == Status::Ok);
    Record r = recordOf(w);
    CHECK(r.slot.state == SlotState::Installed && r.slot.app.equals("alpha"));
    CHECK(
        r.data.state == DataState::Owned && r.data.owner.equals("alpha") &&
        r.data.format.equals("alpha-lfs-1")
    );
    CHECK(launchable(w));
    // Adoption is for a blank record only.
    CHECK(adopt(w, "alpha") == Status::OpPending);
}

// The owner's proof-of-concept sequence: save A, install B, save B, restore A, restore B.
static void test_milestone_save_install_restore_round_trip() {
    World w;
    CHECK(adopt(w, "alpha") == Status::Ok);
    uint32_t a1 = saveNow(w);
    CHECK(a1 != 0);
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.head() == 0xE9);
    CHECK(w.data() == blank());
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    CHECK(b1 > a1);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.slotApp() == "alpha" && w.data() == w.latest["alpha"]);
    w.run("alpha", 2);
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.data() == w.latest["bravo"]);
    // alpha's newer data was saved on the way out.
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
    CHECK(launchable(w));
    CHECK(othersUntouched(w));
    CHECK(!recordOf(w).pending());
}

// Lab model: gap (b): "Fresh Install" started the new guest on the previous guest's data.
static void test_fresh_start_never_inherits_the_previous_guests_data() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.data() == blank());
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
}

// Lab model: safeguard flaw 1: capture-then-disable let the outgoing guest run after its capture.
static void test_the_outgoing_guest_is_disabled_before_its_capture() {
    World w;
    adopt(w, "alpha");
    bool sawCapture = false, enabledDuringCapture = false;
    w.sd.onWrite = [&](const std::string &p) {
        if (p.compare(0, 10, "/lc/state/") == 0) {
            sawCapture = true;
            if (w.head() == 0xE9) enabledDuringCapture = true;
        }
    };
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(sawCapture);
    CHECK(!enabledDuringCapture);
}

static void test_the_barrier_needs_a_later_boot_session() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        CHECK(e.resume() == Status::NeedsReboot); // same session: still waiting
    }
    CHECK(resumeNow(w) == Status::NeedsReboot);
    CHECK(w.data() == w.latest["alpha"]); // nothing overwritten yet
    CHECK(w.head() != 0xE9);
    CHECK(!launchable(w));
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo");
}

// Lab model: SD-REVERT: a copy verified in the same session can still be lost; the barrier
// re-verifies it after a reboot and captures again instead of overwriting its source.
static void test_a_copy_lost_across_the_reboot_is_taken_again_before_overwriting() {
    World w;
    adopt(w, "alpha");
    w.sd.settle();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
    w.reboot(true); // the card reverts this session's writes
    CHECK(!w.sdHasCopy("alpha", w.latest["alpha"]));
    CHECK(resumeNow(w) == Status::NeedsReboot); // captured again, under a new number
    CHECK(w.data() == w.latest["alpha"]);
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.data() == blank());
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
}

static void test_a_copy_saved_in_an_earlier_session_spares_the_extra_reboot() {
    World w;
    adopt(w, "alpha");
    saveNow(w);
    w.reboot();
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::Ok);
    CHECK(w.slotApp() == "bravo");
}

static void test_a_copy_saved_in_the_same_session_still_waits_for_the_barrier() {
    World w;
    adopt(w, "alpha");
    saveNow(w);
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    CHECK(w.data() == w.latest["alpha"]);
}

// The owner's barrier is a full power cycle with USB unplugged. A reboot without one (a software
// reset, a deep-sleep wake, a watchdog) never passes it, however often: nothing is overwritten,
// the guest stays disabled, and the record keeps the switch until a boot that began from power-on
// resumes it.
static void test_the_barrier_needs_a_power_cycle_not_a_reboot() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    for (int i = 0; i < 3; ++i) {
        w.reboot(false, false);
        CHECK(resumeNow(w) == Status::NeedsReboot);
        CHECK(w.data() == w.latest["alpha"] && w.head() != 0xE9 && !launchable(w));
        Record r = recordOf(w);
        CHECK(r.pending() && r.op.phase == Phase::Captured);
    }
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.data() == blank() && w.sdHasCopy("alpha", w.latest["alpha"]));
}

// Why a reboot isn't the barrier: the card kept power, so a copy it reported written can still be
// lost when the power does go. The power-on boot then finds the copy gone and captures again under
// a new number instead of overwriting its source.
static void test_a_copy_lost_after_a_reboot_without_a_power_cycle_is_taken_again() {
    World w;
    adopt(w, "alpha");
    w.sd.settle();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.reboot(false, false);
    CHECK(resumeNow(w) == Status::NeedsReboot && w.data() == w.latest["alpha"]);
    w.reboot(true); // the power goes, and the card reverts what it never stored
    CHECK(!w.sdHasCopy("alpha", w.latest["alpha"]));
    CHECK(resumeNow(w) == Status::NeedsReboot); // captured again
    CHECK(w.data() == w.latest["alpha"] && w.sdHasCopy("alpha", w.latest["alpha"]));
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.data() == blank() && w.sdHasCopy("alpha", w.latest["alpha"]));
}

// A copy saved before a reboot without a power cycle is no more durable than one written now: the
// switch still waits for a power-on boot.
static void test_a_copy_saved_before_a_reboot_without_a_power_cycle_still_waits() {
    World w;
    adopt(w, "alpha");
    saveNow(w);
    w.reboot(false, false);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    CHECK(w.data() == w.latest["alpha"] && !launchable(w));
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok && w.slotApp() == "bravo");
}

// Lab model: safeguard flaw 2: a same-app restore rolled newer live data back.
static void test_restoring_the_same_app_saves_its_newer_live_data_first() {
    World w;
    adopt(w, "alpha");
    uint32_t g1 = saveNow(w);
    auto v1 = w.latest["alpha"];
    w.run("alpha", 2);
    CHECK(switchTo(w, "alpha", Choice::Restore, g1) == Status::Ok);
    CHECK(w.data() == v1);
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"])); // v2 kept on the card
    w.latest["alpha"] = v1;                         // the owner chose to roll back
    CHECK(launchable(w));
}

static void test_keep_reinstalls_the_same_app_without_touching_its_data() {
    World w;
    adopt(w, "alpha");
    size_t files = w.sd.files.size();
    CHECK(switchTo(w, "alpha", Choice::Keep) == Status::Ok);
    CHECK(w.data() == w.latest["alpha"]);
    CHECK(w.sd.files.size() == files); // no capture was needed
    CHECK(w.slotApp() == "alpha" && w.head() == 0xE9);
    CHECK(launchable(w));
}

static void test_keep_refuses_another_apps_data_or_another_format() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Keep) == Status::NotOwnData);
    Package p = w.pkgs["alpha"];
    p.format = "alpha-lfs-2";
    w.putPackage(p, manifestJson(p));
    CHECK(switchTo(w, "alpha", Choice::Keep) == Status::StateIncompatible);
    CHECK(!recordOf(w).pending());
    CHECK(w.head() == 0xE9 && w.data() == w.latest["alpha"]);
}

static void test_restore_needs_a_compatible_verified_generation() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::NoGeneration);
    CHECK(switchTo(w, "bravo", Choice::Restore, 5) == Status::NoGeneration);
    // A generation saved under another state format is not restored into this one.
    uint32_t g = saveNow(w);
    Package p = w.pkgs["alpha"];
    p.format = "alpha-lfs-2";
    w.putPackage(p, manifestJson(p));
    CHECK(switchTo(w, "alpha", Choice::Restore, g) == Status::StateIncompatible);
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::StateIncompatible);
    CHECK(!recordOf(w).pending());
    CHECK(w.head() == 0xE9);
}

static void test_an_explicit_generation_restores_exactly_that_one() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    auto v1 = w.latest["bravo"];
    w.run("bravo", 2);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok); // captures bravo v2
    CHECK(switchTo(w, "bravo", Choice::Restore, b1) == Status::Ok);
    CHECK(w.data() == v1);
    CHECK(w.sdHasCopy("bravo", w.latest["bravo"])); // v2 still on the card
}

// Lab model: #20: a corrupt copy was written back and reported restored.
static void test_a_corrupt_generation_is_refused_before_anything_is_erased() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.sd.files[genFile("bravo", b1, ".bin")][100] ^= 0x40;
    auto before = w.flash.mem;
    CHECK(switchTo(w, "bravo", Choice::Restore, b1) == Status::GenerationCorrupt);
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::GenerationCorrupt); // b1 is its latest
    CHECK(!recordOf(w).pending());
    CHECK(w.flash.mem == before);
}

// Lab model: safeguard flaw 3: a retry silently fell back to an older generation.
static void test_a_resumed_switch_never_falls_back_to_an_older_generation() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    auto v1 = w.latest["bravo"];
    w.run("bravo", 2);
    uint32_t b2 = saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.run("alpha", 7); // new data, so leaving alpha needs a capture and the barrier
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Restore, 0}) == Status::NeedsReboot);
        CHECK(e.record().op.restore.gen == b2);
    }
    w.reboot();
    w.sd.files[genFile("bravo", b2, ".bin")][7] ^= 0x01; // the pinned copy rots
    CHECK(resumeNow(w) == Status::GenerationCorrupt);
    CHECK(resumeNow(w) == Status::GenerationCorrupt);
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.phase == Phase::Writing && r.op.restore.gen == b2);
    CHECK(w.head() != 0xE9);
    CHECK(!launchable(w));
    // The owner accepts the loss of b2 explicitly and picks b1.
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.abort() == Status::NotAllowedInPhase);
        CHECK(e.recover(Choice::Restore, b1) == Status::Ok);
    }
    CHECK(w.data() == v1 && w.slotApp() == "bravo" && launchable(w));
}

static void test_recovery_can_choose_a_deliberate_fresh_start() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.run("alpha", 7);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Restore, b1}) == Status::NeedsReboot);
    }
    w.reboot();
    w.sd.inserted = true;
    w.sd.files.erase(genFile("bravo", b1, ".bin")); // its sidecar stays: a corrupt generation
    CHECK(resumeNow(w) == Status::GenerationCorrupt);
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.recover(Choice::Keep, 0) == Status::BadRequest);
    CHECK(e.recover(Choice::Fresh, 0) == Status::Ok);
    CHECK(w.data() == blank() && w.slotApp() == "bravo");
}

static void test_abort_before_any_overwrite_reenables_the_outgoing_guest() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        CHECK(w.head() == 0x00);
        CHECK(e.abort() == Status::Ok);
    }
    CHECK(w.head() == 0xE9 && w.slotApp() == "alpha" && w.data() == w.latest["alpha"]);
    CHECK(!recordOf(w).pending());
    CHECK(launchable(w));
    CHECK(othersUntouched(w));
}

static void test_abort_without_the_outgoing_package_leaves_it_disabled() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.sd.files.erase("/lc/pkg/alpha/alpha.bin");
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.abort() == Status::OutgoingPackageUnavailable);
    CHECK(w.head() != 0xE9);
    CHECK(e.record().pending());
    CHECK(!e.launchAllowed());
    // A changed package (another digest) is not accepted either.
    Package other = w.pkgs["alpha"];
    other.image[10] ^= 1;
    w.putPackage(other, manifestJson(other));
    CHECK(e.abort() == Status::OutgoingPackageUnavailable);
    w.putPackage(w.pkgs["alpha"], manifestJson(w.pkgs["alpha"]));
    CHECK(e.abort() == Status::Ok);
    CHECK(w.head() == 0xE9 && w.slotApp() == "alpha");
}

// Lab model: safeguard flaw 4: recovery of an interrupted keep demanded a generation.
static void test_an_interrupted_keep_finishes_without_any_generation() {
    for (long k = 0;; ++k) {
        World w;
        adopt(w, "alpha");
        w.sd.settle();
        bool cut = cutDuring(k, [&] { switchTo(w, "alpha", Choice::Keep); });
        if (!cut) break;
        w.reboot();
        Status s = Status::Ok;
        Record r = recordOf(w);
        if (r.pending()) s = drive(w, [](Engine &e) { return e.resume(); });
        else s = switchTo(w, "alpha", Choice::Keep);
        CHECK(s == Status::Ok);
        CHECK(w.data() == w.latest["alpha"] && w.slotApp() == "alpha" && launchable(w));
        for (auto &kv : w.sd.files) CHECK(kv.first.compare(0, 10, "/lc/state/") != 0);
    }
}

static void test_a_slot_that_no_longer_holds_the_recorded_image_is_refused() {
    World w;
    adopt(w, "alpha");
    w.flash.mem[kApp + 0x2000] ^= 0x10; // something else wrote the slot
    auto before = w.flash.mem;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::OwnerUnknown);
    CHECK(w.flash.mem == before);
    CHECK(!recordOf(w).pending());
}

static void test_package_problems_are_refused_before_any_write() {
    World w;
    adopt(w, "alpha");
    auto before = w.flash.mem;
    auto refuse = [&](const char *app, Status want) {
        CHECK(switchTo(w, app, Choice::Fresh) == want);
        CHECK(w.flash.mem == before);
        CHECK(!recordOf(w).pending());
    };
    refuse("nosuch", Status::PackageMissing);
    refuse("Bad/Id", Status::ManifestInvalid);
    Package p = w.pkgs["bravo"];
    std::vector<uint8_t> good = p.image;
    w.sd.files["/lc/pkg/bravo/bravo.bin"][200] ^= 1; // digest mismatch
    refuse("bravo", Status::PackageCorrupt);
    w.sd.files["/lc/pkg/bravo/bravo.bin"] = std::vector<uint8_t>(good.begin(), good.end() - 1); // truncated
    refuse("bravo", Status::PackageCorrupt);
    w.sd.files["/lc/pkg/bravo/bravo.bin"] = good;
    Package notEsp = p;
    notEsp.image[0] = 0x00; // not an ESP image (digest consistent)
    w.putPackage(notEsp, manifestJson(notEsp));
    refuse("bravo", Status::PackageCorrupt);
    Package big{"bravo", pattern(5, kAppSize + 1), "bravo-lfs-1"};
    plausibleHeader(big.image);
    w.putPackage(big, manifestJson(big));
    refuse("bravo", Status::ImageTooLarge);
    std::string shape = manifestJson(p);
    std::string want = "\"size\":" + std::to_string(kDataSize);
    shape.replace(shape.find(want), want.size(), "\"size\":" + std::to_string(kDataSize * 2));
    w.putPackage(p, shape);
    refuse("bravo", Status::DataShapeMismatch);
    w.putPackage(
        p,
        manifestJson(p, "", "\"fs_only\":true,\"nvs_state\":false,\"raw_flash\":true,\"self_update\":false")
    );
    refuse("bravo", Status::NotAdmitted);
    w.putPackage(p, manifestJson(p));
    w.sd.inserted = false;
    refuse("bravo", Status::NoSd);
    w.sd.inserted = true;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
}

static void test_a_package_changed_mid_operation_is_never_enabled() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.reboot();
    Package changed = w.pkgs["bravo"];
    changed.image[300] ^= 0x80;
    w.putPackage(changed, manifestJson(changed));
    CHECK(resumeNow(w) == Status::PackageCorrupt);
    CHECK(w.head() != 0xE9);
    w.putPackage(changed, manifestJson(w.pkgs["bravo"])); // manifest restored, image still changed
    CHECK(resumeNow(w) == Status::PackageCorrupt);
    CHECK(w.head() != 0xE9);
    w.putPackage(w.pkgs["bravo"], manifestJson(w.pkgs["bravo"]));
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo");
}

static void test_a_full_card_is_refused_before_any_write() {
    World w;
    adopt(w, "alpha");
    w.sd.free = kDataSize; // less than a copy plus its sidecar room
    auto before = w.flash.mem;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::SdFull);
    uint32_t gen = 0;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.save(gen) == Status::SdFull);
    CHECK(w.flash.mem == before);
}

static void test_a_failed_capture_stops_with_the_guest_disabled_and_its_data_intact() {
    World w;
    adopt(w, "alpha");
    w.sd.failWrite = [](const std::string &p) { return p.size() > 4 && p.substr(p.size() - 4) == ".bin"; };
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::CaptureFailed);
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.phase == Phase::Leaving);
    CHECK(w.head() != 0xE9 && w.data() == w.latest["alpha"]);
    CHECK(!launchable(w));
    w.sd.failWrite = nullptr;
    CHECK(drive(w, [](Engine &e) { return e.resume(); }) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.sdHasCopy("alpha", w.latest["alpha"]));
}

// Lab model: #19/#20: a short write became "the last backup".
static void test_a_short_copy_is_never_committed() {
    World w;
    adopt(w, "alpha");
    w.sd.lostTail = 100;
    uint32_t gen = 0;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.save(gen) == Status::CaptureFailed);
    }
    for (auto &kv : w.sd.files)
        CHECK(
            kv.first.find(".json") == std::string::npos || kv.first.find("/lc/state/") == std::string::npos
        );
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::CaptureFailed);
    CHECK(w.data() == w.latest["alpha"] && w.head() != 0xE9);
}

static void test_card_removal_mid_operation_waits_and_resumes() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.reboot();
    w.sd.inserted = false;
    CHECK(resumeNow(w) == Status::NoSd);
    CHECK(w.data() == w.latest["alpha"] && !launchable(w));
    w.sd.inserted = true;
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo");
}

// Lab model: H5 / RecordPlacement: a guest's nvs_flash_erase must not touch ownership.
static void test_an_nvs_wipe_leaves_ownership_and_pending_operations_intact() {
    World w;
    adopt(w, "alpha");
    std::fill(w.flash.mem.begin() + 0x9000, w.flash.mem.begin() + 0xE000, 0xFF);
    w.initial = w.flash.mem;
    CHECK(launchable(w));
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.reboot();
    std::fill(w.flash.mem.begin() + 0x9000, w.flash.mem.begin() + 0xE000, 0x00);
    w.initial = w.flash.mem;
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.target.equals("bravo"));
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && othersUntouched(w));
}

static void test_prune_keeps_the_newest_and_never_runs_while_pending() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> gens;
    for (uint32_t v = 2; v <= 5; ++v) {
        w.run("alpha", v);
        gens.push_back(saveNow(w));
    }
    size_t removed = 0;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(pruneApp(e, "alpha", 0, removed) == Status::BadRequest);
        CHECK(pruneApp(e, "alpha", 2, removed) == Status::Ok);
    }
    CHECK_EQ(removed, size_t(2));
    CHECK(
        !w.sd.files.count(genFile("alpha", gens[0], ".json")) &&
        !w.sd.files.count(genFile("alpha", gens[0], ".bin"))
    );
    CHECK(
        w.sd.files.count(genFile("alpha", gens[3], ".bin")) &&
        w.sd.files.count(genFile("alpha", gens[2], ".bin"))
    );
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) != Status::Ok);
        CHECK(pruneApp(e, "alpha", 1, removed) == Status::OpPending);
    }
}

// A sidecar the card reports removed but keeps: its copy stays, so the pair is still a saved
// state, never a sidecar naming a copy that is gone. Once the sidecar is gone, the copy goes.
static void test_a_copy_is_removed_only_once_its_sidecar_is_gone() {
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    Library lib(w.sd, w.hasher);
    Generation out;
    w.sd.staleRemove = [&](const std::string &p) { return p == genFile("alpha", g, ".json"); };
    CHECK(!lib.removeGeneration("alpha", g));
    CHECK(lib.verifyGeneration("alpha", g, w.layout.data, out) == Status::Ok);
    w.sd.staleRemove = nullptr;
    w.sd.failRemove = [&](const std::string &p) { return p == genFile("alpha", g, ".bin"); };
    CHECK(!lib.removeGeneration("alpha", g));
    CHECK(!w.sd.files.count(genFile("alpha", g, ".json")) && w.sd.files.count(genFile("alpha", g, ".bin")));
    w.sd.failRemove = nullptr;
    CHECK(lib.removeGeneration("alpha", g) && !w.sd.files.count(genFile("alpha", g, ".bin")));
}

// removeGeneration reports success only from a complete listing: a listing that fails before it
// starts, or after the sidecar went, stops it with the copy untouched; and names are matched as
// FAT does, ignoring case, so a sidecar listed in another case still counts as there.
static void test_removing_a_copy_needs_a_complete_listing() {
    for (int fail = 1; fail <= 2; ++fail) {
        World w;
        adopt(w, "alpha");
        const uint32_t g = saveNow(w);
        Library lib(w.sd, w.hasher);
        int n = 0;
        w.sd.failList = [&](const std::string &) { return ++n == fail; };
        CHECK(!lib.removeGeneration("alpha", g));
        CHECK(w.sd.files.count(genFile("alpha", g, ".bin")) == 1);
        CHECK(w.sd.files.count(genFile("alpha", g, ".json")) == (fail == 1 ? 1u : 0u));
    }
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    std::string upper = genFile("alpha", g, ".json");
    for (size_t i = upper.rfind('/') + 1; i < upper.size(); ++i) upper[i] = char(std::toupper(upper[i]));
    w.sd.files[upper] = w.sd.files[genFile("alpha", g, ".json")]; // the card lists it in upper case
    w.sd.files.erase(genFile("alpha", g, ".json"));
    Library lib(w.sd, w.hasher);
    CHECK(!lib.removeGeneration("alpha", g));
    CHECK(w.sd.files.count(genFile("alpha", g, ".bin")) == 1 && w.sd.files.count(upper) == 1);
}

static void test_discard_is_explicit_and_spares_no_data() {
    World w;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.discard() == Status::Ok); // blank record: start empty
    CHECK(w.head() == 0x00);
    CHECK(!e.launchAllowed());
    Record r = e.record();
    CHECK(r.slot.state == SlotState::Empty && r.data.state == DataState::Empty);
    size_t files = w.sd.files.size();
    w.latest.erase("alpha"); // the owner discarded it
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.sd.files.size() == files); // nothing to save
    CHECK(w.data() == blank());
}

static void test_a_damaged_image_found_at_enabling_is_rewritten() {
    bool reached = false;
    for (long k = 0; k < 4000 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.reboot();
        bool cut = cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); });
        if (!cut) break;
        w.reboot();
        Record r = recordOf(w);
        if (r.op.phase != Phase::Enabling || w.head() != 0xFF) continue;
        reached = true;
        w.flash.mem[kApp + 0x3000] ^= 0x04; // a bit lost after the write was verified
        CHECK(resumeNow(w) == Status::Ok);
        CHECK(w.slotApp() == "bravo" && w.head() == 0xE9 && launchable(w));
    }
    CHECK(reached);
}

static void test_the_engine_never_writes_outside_its_slots() {
    World w;
    std::vector<std::pair<uint32_t, size_t>> writes;
    w.flash.onWrite = [&](uint32_t a, size_t n) { writes.push_back({a, n}); };
    adopt(w, "alpha");
    switchTo(w, "bravo", Choice::Fresh);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    switchTo(w, "alpha", Choice::Restore);
    for (auto &wr : writes) {
        bool ok = (wr.first >= kApp && wr.first + wr.second <= kApp + kAppSize) ||
                  (wr.first >= kData && wr.first + wr.second <= kData + kDataSize) ||
                  (wr.first >= kRec && wr.first + wr.second <= kRec + kRecSize);
        CHECK(ok);
    }
    CHECK(!writes.empty());
}

static void test_record_wear_per_switch_is_bounded() {
    World w;
    adopt(w, "alpha");
    long before = 0;
    for (uint32_t i = 0; i < 8; ++i) before += w.flash.sectorErases[kRec + i * 0x1000];
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    long total = -before, hottest = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        total += w.flash.sectorErases[kRec + i * 0x1000];
        hottest = std::max(hottest, w.flash.sectorErases[kRec + i * 0x1000]);
    }
    // Leaving, capture reserved, Captured, Writing, Enabling, done: six writes round the ring.
    CHECK(total <= 6);
    CHECK(hottest <= 1);
    std::printf("    record writes per switch (with capture and barrier): %ld, round a ring of 8\n", total);
}

// A hashing failure must never count as a match: with every digest from the n-th on failing
// (as zeros), comparisons of two failed digests would agree if a caller ignored the failure.
static void test_a_hashing_failure_never_verifies_anything() {
    long finished = 0;
    for (long n = 0; n < 400; ++n) {
        World w;
        adopt(w, "alpha");
        auto keepAlpha = w.latest["alpha"];
        w.hasher.failAfter = n;
        Status s = switchTo(w, "bravo", Choice::Fresh);
        const bool failedSomewhere = w.hasher.failAfter == 0;
        w.hasher.failAfter = -1;
        CHECK(othersUntouched(w));
        if (w.head() == 0xE9) {
            std::string app = w.slotApp();
            CHECK((app == "alpha" && w.data() == keepAlpha) || (app == "bravo" && w.data() == blank()));
        }
        CHECK(w.data() == keepAlpha || w.sdHasCopy("alpha", keepAlpha));
        if (s == Status::Ok && !failedSomewhere) {
            ++finished;
            break;
        }
        if (s == Status::Ok) CHECK(w.slotApp() == "bravo" && w.data() == blank());
        if (recordOf(w).pending()) s = drive(w, [](Engine &e) { return e.resume(); });
        else if (w.slotApp() != "bravo") s = switchTo(w, "bravo", Choice::Fresh);
        CHECK(s == Status::Ok);
        CHECK(w.slotApp() == "bravo" && w.data() == blank() && launchable(w));
        CHECK(w.sdHasCopy("alpha", keepAlpha));
    }
    CHECK(finished == 1);
}

// A lost newest copy: an app with an older verified copy whose newest capture the card
// loses afterwards. "Restore latest" must refuse, never restore the older copy silently; the older
// one is restored only when the owner names it.
static void test_a_lost_latest_copy_is_never_silently_replaced_by_an_older_one() {
    World w;
    adopt(w, "alpha");
    uint32_t a1 = saveNow(w);
    auto v1 = w.latest["alpha"];
    w.run("alpha", 2);
    w.reboot();
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok); // captures alpha v2 (newer than a1)
    uint32_t a2 = recordOf(w).marks[0].gen.gen;
    CHECK(a2 > a1 && w.sdHasCopy("alpha", w.latest["alpha"]));
    w.latest["bravo"] = blank();
    // The card later loses the newest copy (reverted, rotted or deleted on a host).
    w.sd.files.erase(genFile("alpha", a2, ".bin"));
    w.sd.files.erase(genFile("alpha", a2, ".json"));
    auto before = w.flash.mem;
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::NoGeneration);
    CHECK(w.flash.mem == before && !recordOf(w).pending());
    // A copy whose content changed under the same number is refused too.
    w.sd.files[genFile("alpha", a2, ".bin")] = w.sd.files[genFile("alpha", a1, ".bin")];
    std::string side(
        w.sd.files[genFile("alpha", a1, ".json")].begin(), w.sd.files[genFile("alpha", a1, ".json")].end()
    );
    char from[16], to[16];
    std::snprintf(from, sizeof from, "\"gen\":%u", a1);
    std::snprintf(to, sizeof to, "\"gen\":%u", a2);
    side.replace(side.find(from), std::strlen(from), to);
    w.sd.files[genFile("alpha", a2, ".json")] = std::vector<uint8_t>(side.begin(), side.end());
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::GenerationCorrupt);
    CHECK(w.flash.mem == before);
    // Naming the older copy is the owner's explicit rollback.
    CHECK(switchTo(w, "alpha", Choice::Restore, a1) == Status::Ok);
    CHECK(w.slotApp() == "alpha" && w.data() == v1);
}

// A record write the chip acknowledges but doesn't keep is caught by the read-back before
// anything acts on it; the same engine (the device keeps one per boot) then holds the record in
// force, not the one it failed to write.
static void test_a_record_write_the_chip_drops_is_detected() {
    World w;
    adopt(w, "alpha");
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    w.flash.ignoreProgram = [](uint32_t a, size_t) { return a >= kRec && a < kRec + kRecSize; };
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::RecordWriteFailed);
    w.flash.ignoreProgram = nullptr;
    CHECK(w.head() == 0xE9 && w.data() == w.latest["alpha"]); // nothing disabled or written
    CHECK(!e.record().pending() && e.record().slot.app.equals("alpha"));
    CHECK(e.launchAllowed());
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
}

// The latest mark is normally an app's highest-numbered copy; a copy brought onto the card from
// elsewhere (a host, another card) can carry a higher number. Prune must still keep the mark.
static void test_prune_keeps_the_latest_copy_even_when_outnumbered() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    uint32_t g = saveNow(w);
    const uint32_t foreign = g + 50;
    w.sd.files[genFile("alpha", foreign, ".bin")] = w.sd.files[genFile("alpha", g, ".bin")];
    std::string side(
        w.sd.files[genFile("alpha", g, ".json")].begin(), w.sd.files[genFile("alpha", g, ".json")].end()
    );
    char from[16], to[16];
    std::snprintf(from, sizeof from, "\"gen\":%u", g);
    std::snprintf(to, sizeof to, "\"gen\":%u", foreign);
    side.replace(side.find(from), std::strlen(from), to);
    w.sd.files[genFile("alpha", foreign, ".json")] = std::vector<uint8_t>(side.begin(), side.end());
    size_t removed = 0;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(pruneApp(e, "alpha", 1, removed) == Status::Ok);
    }
    CHECK(w.sd.files.count(genFile("alpha", g, ".bin")) == 1);
    w.reboot();
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.data() == w.latest["alpha"]);
}

// A pinned copy replaced on the card by a different but self-consistent pair (file and sidecar
// agree) is refused before the data slot is erased, not discovered after writing it.
static void test_a_swapped_pinned_copy_is_refused_before_erasing() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    w.run("bravo", 2);
    uint32_t b2 = saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.run("alpha", 7);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Restore, b1}) == Status::NeedsReboot);
    }
    w.reboot();
    // b1's number now names b2's content, with a matching sidecar.
    w.sd.files[genFile("bravo", b1, ".bin")] = w.sd.files[genFile("bravo", b2, ".bin")];
    std::string side(
        w.sd.files[genFile("bravo", b2, ".json")].begin(), w.sd.files[genFile("bravo", b2, ".json")].end()
    );
    char from[16], to[16];
    std::snprintf(from, sizeof from, "\"gen\":%u", b2);
    std::snprintf(to, sizeof to, "\"gen\":%u", b1);
    side.replace(side.find(from), std::strlen(from), to);
    w.sd.files[genFile("bravo", b1, ".json")] = std::vector<uint8_t>(side.begin(), side.end());
    auto dataBefore = w.data();
    CHECK(resumeNow(w) == Status::GenerationCorrupt);
    CHECK(w.data() == dataBefore); // not erased
    CHECK(w.head() != 0xE9 && !launchable(w));
}

// A data write the chip acknowledges but drops must fail the restore's read-back, and the app
// must never be enabled on what the slot actually holds.
static void test_a_dropped_data_write_is_caught_before_enabling() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.flash.ignoreProgram = [](uint32_t a, size_t) { return a == kData + 0x1000; };
    Status s = switchTo(w, "bravo", Choice::Restore);
    CHECK(s == Status::VerifyFailed);
    CHECK(w.head() != 0xE9 && !launchable(w));
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.phase == Phase::Writing);
    w.flash.ignoreProgram = nullptr;
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.data() == w.latest["bravo"] && launchable(w));
}

// While an operation is recorded, the managed app may not be launched even if its image is still
// enabled (a cut after the operation was recorded, before the disable landed).
static void test_no_launch_while_an_operation_is_recorded() {
    bool reached = false;
    for (long k = 0; k < 50 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        if (!cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); })) break;
        w.reboot();
        if (!recordOf(w).pending() || w.head() != 0xE9) continue;
        reached = true;
        CHECK(!launchable(w));
    }
    CHECK(reached);
}

// A record whose slot names one app and whose data names another (never written by the engine,
// but possible from a defect or a foreign writer) must not let either launch.
static void test_a_record_with_mismatched_owners_never_launches() {
    World w;
    adopt(w, "alpha");
    Record r = recordOf(w);
    r.data.owner.set("bravo");
    r.data.format.set("bravo-lfs-1");
    // The layout fingerprint follows the 12-byte header of the copy adopt() wrote.
    Digest fp;
    std::memcpy(fp.b, w.flash.mem.data() + kRec + 12, 32);
    RecordStore st(w.flash, w.hasher, kRec, 8, fp);
    Record cur;
    CHECK(st.load(cur) == RecordLoad::Ok);
    CHECK(st.store(r));
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    CHECK(e.load() == RecordLoad::Ok && e.record().data.owner.equals("bravo"));
    CHECK(w.head() == 0xE9 && w.slotApp() == "alpha");
    CHECK(!e.launchAllowed());
}

// Generation numbers come from the record and are never reused: a copy, once written under a
// number, is never overwritten by a later save or capture.
static void test_generation_numbers_are_never_reused() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    w.reboot();
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok); // captures alpha v2
    uint32_t captured = recordOf(w).marks[0].gen.gen;
    auto capturedBytes = w.sd.files[genFile("alpha", captured, ".bin")];
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    CHECK(b1 != captured);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.run("alpha", 3);
    uint32_t a3 = saveNow(w);
    CHECK(a3 != captured && a3 != b1);
    CHECK(w.sd.files[genFile("alpha", captured, ".bin")] == capturedBytes);
    std::set<uint32_t> seen;
    Library lib(w.sd, w.hasher);
    for (const char *app : {"alpha", "bravo"}) {
        std::vector<uint32_t> gens;
        lib.listGenerations(app, gens);
        for (uint32_t g : gens) CHECK(seen.insert(g).second);
    }
}

// A copy whose sidecar names another partition (label, subtype or size) is refused before
// anything is erased, even when its file verifies: it was not taken from this data slot.
static void test_a_copy_of_another_partition_shape_is_refused() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    std::string side(
        w.sd.files[genFile("bravo", b1, ".json")].begin(), w.sd.files[genFile("bravo", b1, ".json")].end()
    );
    side.replace(side.find("\"label\":\"spiffs\""), 16, "\"label\":\"vfs\"");
    w.sd.files[genFile("bravo", b1, ".json")] = std::vector<uint8_t>(side.begin(), side.end());
    auto before = w.flash.mem;
    CHECK(switchTo(w, "bravo", Choice::Restore, b1) == Status::StateIncompatible);
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::StateIncompatible); // it is bravo's latest
    CHECK(w.flash.mem == before && !recordOf(w).pending());
}

#define LC_FLOW_TESTS                                                                                        \
    T(test_blank_record_refuses_everything_but_setup),                                                       \
        T(test_adopt_requires_the_installed_image_to_be_that_package),                                       \
        T(test_milestone_save_install_restore_round_trip),                                                   \
        T(test_fresh_start_never_inherits_the_previous_guests_data),                                         \
        T(test_the_outgoing_guest_is_disabled_before_its_capture),                                           \
        T(test_the_barrier_needs_a_later_boot_session),                                                      \
        T(test_a_copy_lost_across_the_reboot_is_taken_again_before_overwriting),                             \
        T(test_a_copy_saved_in_an_earlier_session_spares_the_extra_reboot),                                  \
        T(test_a_copy_saved_in_the_same_session_still_waits_for_the_barrier),                                \
        T(test_the_barrier_needs_a_power_cycle_not_a_reboot),                                                \
        T(test_a_copy_lost_after_a_reboot_without_a_power_cycle_is_taken_again),                             \
        T(test_a_copy_saved_before_a_reboot_without_a_power_cycle_still_waits),                              \
        T(test_restoring_the_same_app_saves_its_newer_live_data_first),                                      \
        T(test_keep_reinstalls_the_same_app_without_touching_its_data),                                      \
        T(test_keep_refuses_another_apps_data_or_another_format),                                            \
        T(test_restore_needs_a_compatible_verified_generation),                                              \
        T(test_an_explicit_generation_restores_exactly_that_one),                                            \
        T(test_a_corrupt_generation_is_refused_before_anything_is_erased),                                   \
        T(test_a_resumed_switch_never_falls_back_to_an_older_generation),                                    \
        T(test_recovery_can_choose_a_deliberate_fresh_start),                                                \
        T(test_abort_before_any_overwrite_reenables_the_outgoing_guest),                                     \
        T(test_abort_without_the_outgoing_package_leaves_it_disabled),                                       \
        T(test_an_interrupted_keep_finishes_without_any_generation),                                         \
        T(test_a_slot_that_no_longer_holds_the_recorded_image_is_refused),                                   \
        T(test_package_problems_are_refused_before_any_write),                                               \
        T(test_a_package_changed_mid_operation_is_never_enabled),                                            \
        T(test_a_full_card_is_refused_before_any_write),                                                     \
        T(test_a_failed_capture_stops_with_the_guest_disabled_and_its_data_intact),                          \
        T(test_a_short_copy_is_never_committed), T(test_card_removal_mid_operation_waits_and_resumes),       \
        T(test_an_nvs_wipe_leaves_ownership_and_pending_operations_intact),                                  \
        T(test_prune_keeps_the_newest_and_never_runs_while_pending),                                         \
        T(test_a_copy_is_removed_only_once_its_sidecar_is_gone),                                             \
        T(test_removing_a_copy_needs_a_complete_listing), T(test_discard_is_explicit_and_spares_no_data),    \
        T(test_a_damaged_image_found_at_enabling_is_rewritten),                                              \
        T(test_the_engine_never_writes_outside_its_slots), T(test_record_wear_per_switch_is_bounded),        \
        T(test_a_hashing_failure_never_verifies_anything),                                                   \
        T(test_a_lost_latest_copy_is_never_silently_replaced_by_an_older_one),                               \
        T(test_a_record_write_the_chip_drops_is_detected),                                                   \
        T(test_prune_keeps_the_latest_copy_even_when_outnumbered),                                           \
        T(test_a_swapped_pinned_copy_is_refused_before_erasing),                                             \
        T(test_a_dropped_data_write_is_caught_before_enabling),                                              \
        T(test_no_launch_while_an_operation_is_recorded),                                                    \
        T(test_a_record_with_mismatched_owners_never_launches), T(test_generation_numbers_are_never_reused), \
        T(test_a_copy_of_another_partition_shape_is_refused),
