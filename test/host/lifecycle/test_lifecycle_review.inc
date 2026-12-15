// Independent-review findings, each as a regression (included by test_lifecycle.cpp).

static std::string renumberSidecar(const std::vector<uint8_t> &sidecar, uint32_t from, uint32_t to) {
    std::string side(sidecar.begin(), sidecar.end());
    char a[16], b[16];
    std::snprintf(a, sizeof a, "\"gen\":%u", from);
    std::snprintf(b, sizeof b, "\"gen\":%u", to);
    side.replace(side.find(a), std::strlen(a), b);
    return side;
}

static void putSidecar(World &w, const char *app, uint32_t gen, const std::string &text) {
    w.sd.files[genFile(app, gen, ".json")] = std::vector<uint8_t>(text.begin(), text.end());
}

// ---------------------------------------------------------------- generation numbers vs the card

// A record older than the card (a flash image restored on a host, or an older ring copy winning)
// issues numbers the card already holds: no copy may be written over.
static void test_a_record_older_than_the_card_never_overwrites_a_copy() {
    World w;
    adopt(w, "alpha");
    w.reboot();
    const auto snapshot = w.flash.mem; // a full flash backup right after setup
    w.run("alpha", 2);
    const auto alphaV2 = w.latest["alpha"];
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok); // captures alpha v2
    const auto filesBefore = w.sd.files;
    w.flash.mem = snapshot; // the backup is restored; the card keeps its copies
    w.initial = w.flash.mem;
    w.reboot();
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    CHECK(w.sdHasCopy("alpha", alphaV2));
    for (auto &kv : filesBefore) CHECK(w.sd.files.count(kv.first) && w.sd.files.at(kv.first) == kv.second);
}

// Two devices (two records) using one card: each one's copies survive the other's saves.
static void test_two_records_sharing_a_card_never_overwrite_each_others_copies() {
    World a;
    adopt(a, "alpha");
    a.run("alpha", 2);
    saveNow(a);
    World b;
    b.sd = a.sd; // the card moves to the second device
    adopt(b, "alpha");
    b.run("alpha", 3);
    uint32_t gb = saveNow(b);
    CHECK(b.sdHasCopy("alpha", a.latest["alpha"]));
    CHECK(b.sdHasCopy("alpha", b.latest["alpha"]));
    a.sd = b.sd; // and back
    uint32_t ga = 0;
    a.run("alpha", 4);
    ga = saveNow(a);
    CHECK(ga != gb && a.sdHasCopy("alpha", b.latest["alpha"]) && a.sdHasCopy("alpha", a.latest["alpha"]));
}

// ---------------------------------------------------------------- ownership on save

// A host write that leaves another app in the slot (outside the record) must not get its data
// filed as the recorded owner's latest copy.
static void test_save_refuses_a_slot_holding_another_app() {
    World w;
    adopt(w, "alpha");
    w.installRaw("bravo");
    w.setData(pattern(777, kDataSize));
    w.initial = w.flash.mem;
    const size_t files = w.sd.files.size();
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    uint32_t gen = 0;
    CHECK(e.save(gen) == Status::OwnerUnknown);
    CHECK(gen == 0 && w.sd.files.size() == files);
    for (const LatestMark &m : e.record().marks) CHECK(m.app.empty());
}

// ---------------------------------------------------------------- the outgoing image after an abort

// A cut inside abort, after the outgoing image is enabled again but before the record clears the
// operation, leaves it bootable under Captured. If it runs and changes its data, resume must
// disable it again and capture the new data, never overwrite it with the older copy.
static void test_an_interrupted_abort_then_a_guest_run_is_captured_again() {
    bool reached = false;
    for (long k = 0; k < 400 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        w.run("alpha", 2);
        w.reboot();
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        }
        w.reboot();
        if (!cutDuring(k, [&] {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                e.load();
                e.abort();
            }))
            break;
        w.reboot();
        Record r = recordOf(w);
        if (!(r.pending() && r.op.phase == Phase::Captured && gateOf(w, "alpha") == Engine::Gate::Enabled))
            continue;
        reached = true;
        // A software-class reset boots it: alpha runs and writes new data.
        auto v3 = pattern(31337, kDataSize);
        w.setData(v3);
        w.latest["alpha"] = v3;
        w.reboot();
        CHECK(drive(w, [](Engine &e) { return e.resume(); }) == Status::Ok);
        CHECK(w.slotApp() == "bravo" && w.data() == blank());
        CHECK(w.sdHasCopy("alpha", v3)); // the newer data was captured, not lost
        w.latest["bravo"] = blank();
        CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
        CHECK(w.data() == v3);
    }
    CHECK(reached);
}

// Writing must make the slot unbootable before anything slow: a reset while the package is read
// must not find a bootable image while the record already names the target.
static void test_writing_disables_the_slot_before_reading_the_package() {
    bool reached = false;
    for (long k = 0; k < 400 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.reboot();
        if (!cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); })) break;
        w.reboot();
        Record r = recordOf(w);
        if (!(r.pending() && r.op.phase == Phase::Writing)) continue;
        reached = true;
        w.installRaw("alpha"); // an enabled image in the slot (an older record, interference)
        w.initial = w.flash.mem;
        bool bootableAtRead = false;
        w.sd.failRead = [&](const std::string &p) {
            if (p.find("/lc/pkg/bravo/") == 0 && w.head() == 0xE9) bootableAtRead = true;
            return false;
        };
        resumeNow(w);
        w.sd.failRead = nullptr;
        CHECK(!bootableAtRead);
    }
    CHECK(reached);
}

// ---------------------------------------------------------------- dead ends in Writing/Enabling

// An image already written (held) needs no package to finish: the card may have lost it.
static void test_a_written_image_needs_no_package_to_finish() {
    bool reached = false;
    for (long k = 0; k < 400 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.reboot();
        if (!cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); })) break;
        w.reboot();
        Record r = recordOf(w);
        if (!(r.pending() && r.op.phase == Phase::Writing && gateOf(w, "bravo") == Engine::Gate::Pending))
            continue;
        reached = true;
        w.sd.files.erase("/lc/pkg/bravo/manifest.json");
        w.sd.files.erase("/lc/pkg/bravo/bravo.bin");
        CHECK(resumeNow(w) == Status::Ok);
        CHECK(w.slotApp() == "bravo" && w.data() == blank() && launchable(w));
    }
    CHECK(reached);
}

// An image for another chip passes its digest and would fail the bootloader's check forever:
// refused before any switch is recorded.
static void test_an_image_for_another_chip_is_refused_before_anything_is_recorded() {
    World w;
    adopt(w, "alpha");
    Package p = w.pkgs["bravo"];
    p.image[12] = 2; // ESP32-S2's chip id
    w.putPackage(p, manifestJson(p));
    auto before = w.flash.mem;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::ImageIncompatible);
    CHECK(w.flash.mem == before && !recordOf(w).pending());
    p.image[12] = 9;
    p.image[1] = 0; // no segments
    w.putPackage(p, manifestJson(p));
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::ImageIncompatible);
}

// A target the bootloader never accepts (another IDF's verifier, a silicon revision) stops in
// Writing; the owner can free the slot, and the outgoing data stays saved.
static void test_a_target_the_bootloader_never_accepts_can_be_discarded() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    w.reboot();
    w.check.fail = true;
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::VerifyFailed);
    CHECK(resumeNow(w) == Status::VerifyFailed);
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.abort() == Status::NotAllowedInPhase);
    CHECK(e.discard() == Status::Ok);
    CHECK(!e.record().pending() && w.head() != 0xE9);
    w.check.fail = false;
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.data() == w.latest["alpha"] && launchable(w));
}

// ---------------------------------------------------------------- record setup and discard cuts

static void test_a_cut_in_the_first_record_write_leaves_setup_possible() {
    long cuts = 0;
    for (long k = 0;; ++k) {
        World w;
        if (!cutDuring(k, [&] { adopt(w, "alpha"); })) break;
        ++cuts;
        w.reboot();
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        RecordLoad rl = e.load();
        CHECK(rl == RecordLoad::Blank || rl == RecordLoad::Ok);
        if (rl == RecordLoad::Blank) CHECK(e.adopt("alpha") == Status::Ok);
        CHECK(launchable(w));
    }
    CHECK(cuts > 0);
}

// A cut inside discard: whatever it leaves, the owner can still switch (or finish the discard).
static void test_a_cut_during_discard_still_lets_the_owner_move_on() {
    long cuts = 0;
    for (long k = 0;; ++k) {
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.reboot();
        if (!cutDuring(k, [&] {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                e.load();
                e.discard();
            }))
            break;
        ++cuts;
        w.reboot();
        CHECK(w.head() != 0xE9 || launchable(w));
        Status s = drive(w, [](Engine &e) { return e.beginSwitch({"bravo", Choice::Fresh, 0}); });
        CHECK(s == Status::Ok);
        CHECK(w.slotApp() == "bravo" && launchable(w));
    }
    CHECK(cuts > 0);
}

// ---------------------------------------------------------------- the card

static void test_card_removal_mid_restore_is_a_missing_card() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    saveNow(w);
    w.reboot();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    w.flash.onWrite = [&](uint32_t a, size_t n) {
        if (a == kData + 0x1000 && n == 0x1000) w.sd.inserted = false; // pulled during the copy
    };
    CHECK(switchTo(w, "bravo", Choice::Restore) == Status::NoSd);
    w.flash.onWrite = nullptr;
    // A pulled card offers no lossy choices on the recovery screen.
    for (PendingAction a : pendingActions(recordOf(w), w.sd.inserted))
        CHECK(a != PendingAction::OtherCopy && a != PendingAction::Fresh);
    w.sd.inserted = true;
    CHECK(resumeNow(w) == Status::Ok && w.data() == w.latest["bravo"]);
}

static void test_a_failed_capture_leaves_no_file_behind() {
    World w;
    adopt(w, "alpha");
    w.sd.cluster = 0x8000;
    w.sd.free = 2 * 0x8000 + 0x10000; // room for one copy and its sidecar, in clusters
    int fails = 1;
    w.sd.failWrite = [&](const std::string &p) {
        return p.size() > 5 && p.substr(p.size() - 5) == ".json" && fails-- > 0;
    };
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::CaptureFailed);
    w.sd.failWrite = nullptr;
    for (auto &kv : w.sd.files) CHECK(kv.first.compare(0, 10, "/lc/state/") != 0); // nothing left
    CHECK(drive(w, [](Engine &e) { return e.resume(); }) == Status::Ok);
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
}

static void test_prune_removes_the_files_of_failed_attempts() {
    World w;
    adopt(w, "alpha");
    uint32_t g = saveNow(w);
    w.sd.files[genFile("alpha", g + 7, ".bin")] = pattern(3, kDataSize); // an attempt with no sidecar
    size_t removed = 0;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(pruneApp(e, "alpha", 1, removed) == Status::Ok && removed == 1);
    CHECK(
        !w.sd.files.count(genFile("alpha", g + 7, ".bin")) && w.sd.files.count(genFile("alpha", g, ".bin"))
    );
}

static void test_an_erase_error_stops_and_resumes() {
    World w;
    adopt(w, "alpha");
    saveNow(w);
    w.reboot();
    w.flash.failErase = [](uint32_t s) { return s == kData + 0x2000; };
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::FlashError);
    CHECK(recordOf(w).pending() && w.head() != 0xE9 && !launchable(w));
    w.flash.failErase = nullptr;
    CHECK(resumeNow(w) == Status::Ok && w.data() == blank() && launchable(w));
}

// ---------------------------------------------------------------- the fence

static void test_fat_aliases_of_saved_state_are_refused() {
    World w;
    adopt(w, "alpha");
    FenceState f = fenceFor(w);
    const char *aliases[] = {
        "/lc\\state\\alpha\\00000001.bin",
        "/lc/state./alpha/00000001.json",
        "/lc./state/alpha",
        "/lc /state",
        "/lc/state /alpha",
        "\\lc\\state",
        "///LC//STATE//x",
        "/lc. . /state",
        "/lc/.",
        "/lc/state/..."
    };
    for (const char *p : aliases) {
        bool allowed = fenceSdPathChange(f, p);
        if (allowed) std::printf("    allowed: %s\n", p);
        CHECK(!allowed);
    }
    CHECK(fenceSdPathChange(f, "/lc/pkg/alpha/manifest.json"));
    CHECK(fenceSdPathChange(f, "/lc/statex/a"));
    CHECK(fenceSdPathChange(f, "/ lc/state")); // a leading space is part of FAT's name
    CHECK(fenceSdPathChange(f, "/downloads/fw.bin"));
}

static void test_a_fence_with_too_many_ranges_fails_closed() {
    Region regions[FenceState::kMaxRanges + 2];
    for (size_t i = 0; i < sizeof regions / sizeof regions[0]; ++i) {
        std::snprintf(regions[i].label, sizeof regions[i].label, "r%zu", i);
        regions[i].type = 0x01;
        regions[i].subtype = 0x82;
        regions[i].offset = uint32_t(0x10000 + i * 0x1000);
        regions[i].size = 0x1000;
        regions[i].role = Role::Resident;
    }
    Policy p = {regions, sizeof regions / sizeof regions[0], 0x80000, 2};
    CHECK(!policyValid(p)); // more non-system regions than the fence protects
    ManagedLayout l = {regions[0], regions[1], regions[2], 2};
    FenceState f;
    buildFence(f, LayoutState::Managed, l, p, RecordLoad::Ok, false, true);
    CHECK(f.mode == FenceMode::Blocked);
    CHECK(!fenceRangeWrite(f, 0x70000, 0x1000));
}

static void test_a_table_entry_with_flags_is_a_mismatch() {
    TableEntry t[sizeof kMini / sizeof kMini[0]];
    for (size_t i = 0; i < kPolicy.count; ++i) {
        t[i] = TableEntry{kMini[i].type, kMini[i].subtype, kMini[i].offset, kMini[i].size, {0}, 0};
        std::memcpy(t[i].label, kMini[i].label, 17);
    }
    ManagedLayout l;
    CHECK(resolveLayout(kPolicy, t, kPolicy.count, l) == LayoutState::Managed);
    t[6].flags = 1; // the managed data slot marked encrypted
    CHECK(resolveLayout(kPolicy, t, kPolicy.count, l) == LayoutState::Mismatch);
}

// ---------------------------------------------------------------- persisted formats

// The record encoding and the layout fingerprint are what a provisioned device keeps; a change
// to either must be deliberate (a new record version), so they are pinned here.
static void test_the_persisted_formats_are_pinned() {
    CHECK(
        int(Role::System) == 0 && int(Role::Launcher) == 1 && int(Role::Resident) == 2 &&
        int(Role::ManagedApp) == 3 && int(Role::ManagedData) == 4 && int(Role::Record) == 5
    );
    const Policy &p = cardputerAdvPolicy();
    TableEntry t[16];
    for (size_t i = 0; i < p.count; ++i) {
        t[i] = TableEntry{
            p.regions[i].type, p.regions[i].subtype, p.regions[i].offset, p.regions[i].size, {0}, 0
        };
        std::memcpy(t[i].label, p.regions[i].label, 17);
    }
    ManagedLayout l;
    CHECK(resolveLayout(p, t, p.count, l) == LayoutState::Managed);
    Sha256 h;
    bool ok = false;
    Digest fp = layoutFingerprint(h, l, ok);
    CHECK(ok);
    if (hex(fp) != kCardputerFingerprint) std::printf("    fingerprint %s\n", hex(fp).c_str());
    CHECK(hex(fp) == kCardputerFingerprint);
    World w;
    RecordStore st(w.flash, w.hasher, kRec, 2, fp);
    Record r;
    st.load(r);
    Record a = sampleRecord();
    a.op.phase = Phase::Writing;
    a.op.choice = Choice::Restore;
    a.op.target.set("bravo");
    a.op.restore.gen = 9;
    a.marks[0].app.set("alpha");
    a.marks[0].gen.gen = 3;
    CHECK(st.store(a));
    std::vector<uint8_t> copy(w.flash.mem.begin() + kRec, w.flash.mem.begin() + kRec + RecordStore::kBytes);
    if (hex(sha(copy)) != kRecordCopyDigest) std::printf("    record copy %s\n", hex(sha(copy)).c_str());
    CHECK(hex(sha(copy)) == kRecordCopyDigest);
}

// ---------------------------------------------------------------- the menu's rules

static void test_switch_options_follow_the_record() {
    Record r = sampleRecord(); // alpha installed and owning its data, no marks
    auto opts = switchOptions(r, "alpha", {});
    CHECK(opts.size() == 2 && opts[0].choice == Choice::Keep && opts[1].choice == Choice::Fresh);
    r.marks[0].app.set("alpha");
    r.marks[0].gen.gen = 0x12;
    opts = switchOptions(r, "alpha", {0x3, 0x12, 0x7});
    CHECK(opts.size() == 5);
    CHECK(opts[0].choice == Choice::Restore && opts[0].gen == 0 && std::strstr(opts[0].label, "00000012"));
    CHECK(opts[1].gen == 0x7 && opts[2].gen == 0x3); // every other copy, newest first, none skipped
    CHECK(std::strstr(opts[2].label, "00000003"));
    opts = switchOptions(r, "bravo", {0x1});
    CHECK(
        opts.size() == 2 && opts[0].choice == Choice::Restore && opts[0].gen == 1 &&
        opts[1].choice == Choice::Fresh
    );
}

static void test_pending_actions_follow_the_phase() {
    Record r = sampleRecord();
    CHECK(pendingActions(r, true).empty());
    auto has = [](const std::vector<PendingAction> &v, PendingAction a) {
        for (PendingAction x : v)
            if (x == a) return true;
        return false;
    };
    r.op.phase = Phase::Captured;
    auto v = pendingActions(r, true);
    CHECK(has(v, PendingAction::Abort) && !has(v, PendingAction::Discard) && !has(v, PendingAction::Fresh));
    r.op.phase = Phase::Writing;
    v = pendingActions(r, true);
    CHECK(
        !has(v, PendingAction::Abort) && has(v, PendingAction::Discard) && has(v, PendingAction::OtherCopy)
    );
    v = pendingActions(r, false);
    CHECK(
        !has(v, PendingAction::OtherCopy) && !has(v, PendingAction::Fresh) && has(v, PendingAction::Resume)
    );
    r.op.phase = Phase::Enabling;
    v = pendingActions(r, true);
    CHECK(has(v, PendingAction::Discard) && !has(v, PendingAction::Fresh) && !has(v, PendingAction::Abort));
}

// ---------------------------------------------------------------- guards the first runs left untested

// Before the barrier, nothing may give the outgoing data away.
static void test_recover_and_discard_are_refused_before_the_barrier() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    auto before = w.flash.mem;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.record().op.phase == Phase::Captured);
    CHECK(e.recover(Choice::Fresh, 0) == Status::NotAllowedInPhase);
    CHECK(e.discard() == Status::NotAllowedInPhase);
    CHECK(w.flash.mem == before);
}

static void test_recover_refuses_a_copy_of_another_format() {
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
        e.beginSwitch({"bravo", Choice::Restore, b2});
    }
    w.reboot();
    w.sd.files.erase(genFile("bravo", b2, ".bin"));
    CHECK(resumeNow(w) == Status::GenerationCorrupt);
    std::string side(
        w.sd.files[genFile("bravo", b1, ".json")].begin(), w.sd.files[genFile("bravo", b1, ".json")].end()
    );
    side.replace(side.find("bravo-lfs-1"), 11, "bravo-lfs-0");
    putSidecar(w, "bravo", b1, side);
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.recover(Choice::Restore, b1) == Status::StateIncompatible);
}

// "Save" must not report a copy the card no longer has.
static void test_save_writes_again_when_the_latest_copy_is_gone() {
    World w;
    adopt(w, "alpha");
    uint32_t g = saveNow(w);
    w.sd.files.erase(genFile("alpha", g, ".bin"));
    uint32_t g2 = saveNow(w);
    CHECK(g2 != g && w.sdHasCopy("alpha", w.latest["alpha"]));
}

// The barrier re-verifies the pinned capture, not just any copy under that number.
static void test_a_capture_swapped_across_the_barrier_is_taken_again() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 3);
    uint32_t older = saveNow(w);
    w.run("alpha", 4);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    uint32_t cap = recordOf(w).op.capture.gen;
    w.reboot();
    w.sd.files[genFile("alpha", cap, ".bin")] = w.sd.files[genFile("alpha", older, ".bin")];
    putSidecar(w, "alpha", cap, renumberSidecar(w.sd.files[genFile("alpha", older, ".json")], older, cap));
    CHECK(resumeNow(w) == Status::NeedsReboot); // captured again under a new number
    CHECK(w.data() == w.latest["alpha"]);
    w.reboot();
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.sdHasCopy("alpha", w.latest["alpha"]));
}

// Prune counts only verified copies towards `keep`, and leaves damaged ones alone.
static void test_prune_counts_only_verified_copies() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> g;
    for (uint32_t v = 2; v <= 5; ++v) {
        w.run("alpha", v);
        g.push_back(saveNow(w));
    }
    w.sd.files[genFile("alpha", g[2], ".bin")][5] ^= 1; // g[3] is the latest; g[2] rots
    size_t removed = 0;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(pruneApp(e, "alpha", 2, removed) == Status::Ok);
    CHECK(w.sd.files.count(genFile("alpha", g[1], ".bin")) == 1);
    CHECK(w.sd.files.count(genFile("alpha", g[2], ".bin")) == 1);
    CHECK(w.sd.files.count(genFile("alpha", g[0], ".bin")) == 0);
}

// With more apps than marks, the apps left most recently keep theirs.
static void test_latest_marks_survive_more_apps_than_slots() {
    World w;
    for (int i = 0; i < 10; ++i)
        w.addPackage("app" + std::to_string(i), 0x1100 + i, "fmt-" + std::to_string(i));
    w.initial = w.flash.mem;
    adopt(w, "alpha");
    for (int i = 0; i < 10; ++i) {
        std::string app = "app" + std::to_string(i);
        CHECK(switchTo(w, app.c_str(), Choice::Fresh) == Status::Ok);
        w.latest[app] = blank();
        w.run(app, 1);
    }
    CHECK(switchTo(w, "app8", Choice::Restore) == Status::Ok);
    CHECK(w.data() == w.latest["app8"]);
    CHECK(switchTo(w, "app9", Choice::Restore) == Status::Ok);
    CHECK(w.data() == w.latest["app9"]);
}

// A copy is its app's only when its sidecar says so, under its own number.
static void test_a_copy_filed_under_another_app_or_number_is_refused() {
    World w;
    adopt(w, "alpha");
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    uint32_t b1 = saveNow(w);
    const uint32_t n = 900;
    w.sd.dirs.insert("/lc/state/alpha");
    w.sd.files[genFile("alpha", n, ".bin")] = w.sd.files[genFile("bravo", b1, ".bin")];
    putSidecar(w, "alpha", n, renumberSidecar(w.sd.files[genFile("bravo", b1, ".json")], b1, n));
    Library lib(w.sd, w.hasher);
    Generation g;
    CHECK(lib.verifyGeneration("alpha", n, w.layout.data, g) != Status::Ok); // its sidecar names bravo
    w.sd.files[genFile("bravo", n, ".bin")] = w.sd.files[genFile("bravo", b1, ".bin")];
    w.sd.files[genFile("bravo", n, ".json")] = w.sd.files[genFile("bravo", b1, ".json")]; // says gen b1
    CHECK(lib.verifyGeneration("bravo", n, w.layout.data, g) != Status::Ok);
}

// Data shape is label, subtype and size, in manifests and sidecars.
static void test_every_field_of_the_data_shape_is_checked() {
    World w;
    adopt(w, "alpha");
    Manifest m;
    std::string j = manifestJson(w.pkgs["bravo"]);
    auto with = [&](const std::string &from, const std::string &to) {
        std::string s = j;
        s.replace(s.find(from), from.size(), to);
        return s;
    };
    std::string lbl = with("\"label\":\"spiffs\"", "\"label\":\"vfs\"");
    CHECK(
        parseManifest(lbl.c_str(), lbl.size(), "bravo", m) == Status::Ok &&
        !dataShapeMatches(m, w.layout.data)
    );
    std::string sub = with("\"subtype\":130", "\"subtype\":131");
    CHECK(
        parseManifest(sub.c_str(), sub.size(), "bravo", m) == Status::Ok &&
        !dataShapeMatches(m, w.layout.data)
    );
    std::string wide = with("\"subtype\":130", "\"subtype\":386"); // 0x182 would truncate to 0x82
    CHECK(parseManifest(wide.c_str(), wide.size(), "bravo", m) == Status::ManifestInvalid);
    uint32_t g = saveNow(w);
    std::string side(
        w.sd.files[genFile("alpha", g, ".json")].begin(), w.sd.files[genFile("alpha", g, ".json")].end()
    );
    side.replace(side.find("\"subtype\":130"), 13, "\"subtype\":131");
    putSidecar(w, "alpha", g, side);
    Library lib(w.sd, w.hasher);
    Generation gen;
    CHECK(lib.verifyGeneration("alpha", g, w.layout.data, gen) == Status::StateIncompatible);
}

// ---------------------------------------------------------------- state formats of saved copies

// After a release changes the state format, a copy in the old format may hold the same bytes, but
// it can't be restored into the new one: save must write a copy in the current format.
static void test_save_never_counts_a_copy_in_an_older_format() {
    World w;
    adopt(w, "alpha");
    w.setData(blank());
    w.latest["alpha"] = blank();
    w.initial = w.flash.mem;
    const uint32_t g1 = saveNow(w);               // blank, in alpha-lfs-1
    w.addPackage("alpha", 0x2123, "alpha-lfs-2"); // the same image, a new state format
    CHECK(switchTo(w, "alpha", Choice::Fresh) == Status::Ok);
    const uint32_t g2 = saveNow(w);
    CHECK(g2 != g1);
    Library lib(w.sd, w.hasher);
    Generation g;
    CHECK(
        lib.verifyGeneration("alpha", g2, w.layout.data, g) == Status::Ok && g.format.equals("alpha-lfs-2")
    );
}

// The same for a switch: the capture of the outgoing data is a copy in its current format, so
// "restore latest" finds it afterwards.
static void test_a_copy_in_an_older_format_is_not_reused_as_the_capture() {
    World w;
    adopt(w, "alpha");
    w.setData(blank());
    w.latest["alpha"] = blank();
    w.initial = w.flash.mem;
    saveNow(w);
    w.addPackage("alpha", 0x2123, "alpha-lfs-2");
    CHECK(switchTo(w, "alpha", Choice::Fresh) == Status::Ok);
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    w.latest["bravo"] = blank();
    CHECK(switchTo(w, "alpha", Choice::Restore) == Status::Ok);
    CHECK(w.data() == blank());
}

// ---------------------------------------------------------------- second mutation pass

namespace {
class VecSource : public ByteSource {
public:
    explicit VecSource(const std::vector<uint8_t> &v) : v_(v) {}
    bool get(uint8_t *d, size_t n) override {
        if (at_ + n > v_.size()) return false;
        std::memcpy(d, v_.data() + at_, n);
        at_ += n;
        return true;
    }

private:
    const std::vector<uint8_t> &v_;
    size_t at_ = 0;
};

std::vector<uint8_t> recordSector(World &w, uint32_t i) {
    auto at = w.flash.mem.begin() + kRec + i * 0x1000;
    return std::vector<uint8_t>(at, at + 0x1000);
}

void putRecordSector(World &w, uint32_t i, const std::vector<uint8_t> &s) {
    std::copy(s.begin(), s.end(), w.flash.mem.begin() + kRec + i * 0x1000);
}
} // namespace

// The store itself never writes over a copy, whatever number it is handed: a file or a sidecar
// already there keeps the number.
static void test_the_store_refuses_a_number_already_on_the_card() {
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    const auto bin = w.sd.files[genFile("alpha", g, ".bin")];
    const auto side = w.sd.files[genFile("alpha", g, ".json")];
    const auto other = pattern(4242, kDataSize);
    Digest d;
    w.hasher.begin();
    w.hasher.update(other.data(), other.size());
    CHECK(w.hasher.finish(d));
    Format f;
    f.set("alpha-lfs-1");
    Library lib(w.sd, w.hasher);
    VecSource src(other);
    CHECK(lib.writeGeneration("alpha", g, f, w.layout.data, src, d, w.session) == Status::CaptureFailed);
    CHECK(w.sd.files[genFile("alpha", g, ".bin")] == bin && w.sd.files[genFile("alpha", g, ".json")] == side);
    w.sd.files.erase(genFile("alpha", g, ".bin"));
    VecSource again(other);
    CHECK(lib.writeGeneration("alpha", g, f, w.layout.data, again, d, w.session) == Status::CaptureFailed);
    CHECK(!w.sd.files.count(genFile("alpha", g, ".bin")));
}

// Resumed on a card that filled up after the switch was recorded, the capture stops as "full"
// before writing anything.
static void test_a_card_that_filled_up_stops_the_capture_before_any_write() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    w.reboot();
    bool reached = false;
    for (long k = 0; k < 60 && !reached; ++k) {
        World t = w;
        if (!cutDuring(k, [&] { switchTo(t, "bravo", Choice::Fresh); })) break;
        Record r = recordOf(t);
        if (!(r.pending() && r.op.phase == Phase::Leaving && r.op.capture.gen == 0)) continue;
        reached = true;
        t.reboot();
        const auto files = t.sd.files;
        t.sd.free = int64_t(kDataSize); // less than a copy and its sidecar need
        Engine e(t.flash, t.sd, t.hasher, t.check, t.layout, t.session, t.powerOn);
        e.load();
        CHECK(e.resume() == Status::SdFull);
        CHECK(t.sd.files == files);
    }
    CHECK(reached);
}

// A ring with no valid copy is blank only if every byte of every copy is erased: a sector erased
// only at its start is a damaged record, and setup must not start over it.
static void test_a_sector_erased_only_at_its_start_is_not_blank() {
    World w;
    w.flash.mem[kRec + 0x1000 + 100] = 0x00; // sector 1; sector 0 (where a first write goes) erased
    RecordStore st(w.flash, w.hasher, kRec, 4, kFp);
    Record r;
    CHECK(st.load(r) == RecordLoad::Corrupt);
}

// Two different copies with one sequence number (a write retried after a read-back that failed,
// then read fine) don't make a newer valid copy ambiguous.
static void test_an_older_pair_with_one_number_does_not_hide_a_newer_copy() {
    World w, other;
    Record r;
    RecordStore a(w.flash, w.hasher, kRec, 4, kFp);
    CHECK(a.load(r) == RecordLoad::Blank);
    Record r1 = sampleRecord();
    CHECK(a.store(r1)); // seq 1 in sector 0
    Record r2 = r1;
    r2.nextGen = 99;
    CHECK(a.store(r2)); // seq 2 in sector 1
    RecordStore b(other.flash, other.hasher, kRec, 4, kFp);
    CHECK(b.load(r) == RecordLoad::Blank);
    Record r1b = sampleRecord();
    r1b.nextGen = 55;
    CHECK(b.store(r1b)); // seq 1 with other content
    const auto newest = recordSector(w, 1);
    putRecordSector(w, 1, recordSector(other, 0));
    putRecordSector(w, 2, newest);
    RecordStore c(w.flash, w.hasher, kRec, 4, kFp);
    Record got;
    CHECK(c.load(got) == RecordLoad::Ok);
    CHECK_EQ(got.seq, 2u);
    CHECK_EQ(got.nextGen, 99u);
}

// Bytes after the last field make a copy invalid, even under a matching hash.
static void test_a_copy_with_bytes_after_its_fields_is_refused() {
    World w;
    Record r;
    RecordStore st(w.flash, w.hasher, kRec, 4, kFp);
    CHECK(st.load(r) == RecordLoad::Blank);
    Record r1 = sampleRecord();
    CHECK(st.store(r1));
    Record r2 = r1;
    r2.nextGen = 99;
    CHECK(st.store(r2)); // seq 2 in sector 1
    auto s = recordSector(w, 1);
    const size_t payload = size_t(s[6] | s[7] << 8);
    std::vector<uint8_t> grown(s.begin(), s.begin() + 12 + payload); // header (12 bytes) and fields
    grown.push_back(0x00);
    grown[6] = uint8_t(payload + 1);
    grown[7] = uint8_t((payload + 1) >> 8);
    Digest d;
    w.hasher.begin();
    w.hasher.update(grown.data(), grown.size());
    CHECK(w.hasher.finish(d));
    grown.insert(grown.end(), d.b, d.b + 32);
    grown.resize(0x1000, 0xFF);
    putRecordSector(w, 1, grown);
    RecordStore again(w.flash, w.hasher, kRec, 4, kFp);
    Record got;
    CHECK(again.load(got) == RecordLoad::Ok);
    CHECK_EQ(got.seq, 1u);
}

// A slot whose header has bits the package's header lacks is not the recorded image, even when
// everything after the header matches: a disable only ever clears bits.
static void test_a_header_with_bits_the_package_lacks_is_not_the_recorded_app() {
    World w;
    adopt(w, "alpha");
    const auto &img = w.pkgs["alpha"].image;
    size_t i = 1;
    while (i < 16 && img[i] == 0xFF) ++i;
    CHECK(i < 16);
    w.flash.mem[kApp + i] = 0xFF;
    w.initial = w.flash.mem;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    uint32_t gen = 0;
    CHECK(e.save(gen) == Status::OwnerUnknown);
}

// The outgoing image left enabled by an interrupted abort is disabled before anything in the
// Captured phase can fail.
static void test_captured_disables_the_outgoing_image_before_anything_else() {
    bool reached = false;
    for (long k = 0; k < 400 && !reached; ++k) {
        World w;
        adopt(w, "alpha");
        w.run("alpha", 2);
        w.reboot();
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
        }
        w.reboot();
        if (!cutDuring(k, [&] {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                e.load();
                e.abort();
            }))
            break;
        w.reboot();
        Record r = recordOf(w);
        if (!(r.pending() && r.op.phase == Phase::Captured && gateOf(w, "alpha") == Engine::Gate::Enabled))
            continue;
        reached = true;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        w.hasher.failAfter = 0; // the first hash after loading fails
        CHECK(e.resume() == Status::FlashError);
        w.hasher.failAfter = -1;
        CHECK(gateOf(w, "alpha") == Engine::Gate::Disabled);
    }
    CHECK(reached);
}

// Data changed between Writing and Enabling (a later boot) is written again before the image is
// enabled.
static void test_data_changed_before_enabling_is_written_again() {
    World w;
    adopt(w, "alpha");
    saveNow(w);
    w.reboot();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        e.onEnable([](const char *, void *) { return false; }, nullptr);
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::PrepareFailed);
    }
    CHECK(recordOf(w).op.phase == Phase::Enabling);
    w.flash.mem[kData + 5] = 0x00; // changed outside the engine
    w.reboot();
    CHECK(drive(w, [](Engine &e) { return e.resume(); }) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && w.data() == blank() && launchable(w));
}

// With every mark taken, the capture for a switch never evicts the target's mark: after an
// abort, "restore latest" still finds the target's copy.
static void test_a_full_mark_table_keeps_the_targets_mark_through_an_abort() {
    World w;
    for (int i = 0; i < 10; ++i)
        w.addPackage("app" + std::to_string(i), 0x1100 + i, "fmt-" + std::to_string(i));
    w.initial = w.flash.mem;
    adopt(w, "alpha");
    for (int i = 0; i < 10; ++i) {
        std::string app = "app" + std::to_string(i);
        CHECK(switchTo(w, app.c_str(), Choice::Fresh) == Status::Ok);
        w.latest[app] = blank();
        w.run(app, 1);
    }
    w.reboot();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"app8", Choice::Restore, 0}) == Status::NeedsReboot);
    }
    w.reboot();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.abort() == Status::Ok);
    }
    CHECK(switchTo(w, "app8", Choice::Restore) == Status::Ok);
    CHECK(w.data() == w.latest["app8"]);
}

#define LC_REVIEW_TESTS                                                                                      \
    T(test_a_record_older_than_the_card_never_overwrites_a_copy),                                            \
        T(test_two_records_sharing_a_card_never_overwrite_each_others_copies),                               \
        T(test_save_refuses_a_slot_holding_another_app),                                                     \
        T(test_an_interrupted_abort_then_a_guest_run_is_captured_again),                                     \
        T(test_writing_disables_the_slot_before_reading_the_package),                                        \
        T(test_a_written_image_needs_no_package_to_finish),                                                  \
        T(test_an_image_for_another_chip_is_refused_before_anything_is_recorded),                            \
        T(test_a_target_the_bootloader_never_accepts_can_be_discarded),                                      \
        T(test_a_cut_in_the_first_record_write_leaves_setup_possible),                                       \
        T(test_a_cut_during_discard_still_lets_the_owner_move_on),                                           \
        T(test_card_removal_mid_restore_is_a_missing_card), T(test_a_failed_capture_leaves_no_file_behind),  \
        T(test_prune_removes_the_files_of_failed_attempts), T(test_an_erase_error_stops_and_resumes),        \
        T(test_fat_aliases_of_saved_state_are_refused), T(test_a_fence_with_too_many_ranges_fails_closed),   \
        T(test_a_table_entry_with_flags_is_a_mismatch), T(test_the_persisted_formats_are_pinned),            \
        T(test_switch_options_follow_the_record), T(test_pending_actions_follow_the_phase),                  \
        T(test_recover_and_discard_are_refused_before_the_barrier),                                          \
        T(test_recover_refuses_a_copy_of_another_format),                                                    \
        T(test_save_writes_again_when_the_latest_copy_is_gone),                                              \
        T(test_a_capture_swapped_across_the_barrier_is_taken_again),                                         \
        T(test_prune_counts_only_verified_copies), T(test_latest_marks_survive_more_apps_than_slots),        \
        T(test_a_copy_filed_under_another_app_or_number_is_refused),                                         \
        T(test_every_field_of_the_data_shape_is_checked),                                                    \
        T(test_save_never_counts_a_copy_in_an_older_format),                                                 \
        T(test_a_copy_in_an_older_format_is_not_reused_as_the_capture),                                      \
        T(test_the_store_refuses_a_number_already_on_the_card),                                              \
        T(test_a_card_that_filled_up_stops_the_capture_before_any_write),                                    \
        T(test_a_sector_erased_only_at_its_start_is_not_blank),                                              \
        T(test_an_older_pair_with_one_number_does_not_hide_a_newer_copy),                                    \
        T(test_a_copy_with_bytes_after_its_fields_is_refused),                                               \
        T(test_a_header_with_bits_the_package_lacks_is_not_the_recorded_app),                                \
        T(test_captured_disables_the_outgoing_image_before_anything_else),                                   \
        T(test_data_changed_before_enabling_is_written_again),                                               \
        T(test_a_full_mark_table_keeps_the_targets_mark_through_an_abort), LC_SAFETY_TESTS

// Data ownership and recovery invariants, and removing old copies refused.
#include "test_lifecycle_safety.inc"
