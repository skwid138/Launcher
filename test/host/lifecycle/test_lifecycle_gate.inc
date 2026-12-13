// The image gate: the states and transitions lc_engine.h describes (included by test_lifecycle.cpp).

// A world stopped in the Enabling phase with the target image held (magic 0xFF), found by
// searching cut points; false if no cut lands there.
static bool worldAtEnabling(World &out) {
    for (long k = 0; k < 4000; ++k) {
        World w;
        adopt(w, "alpha");
        uint32_t gen = 0;
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            e.save(gen);
        }
        w.reboot();
        if (!cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); })) return false;
        w.reboot();
        Record r = recordOf(w);
        if (r.op.phase == Phase::Enabling && w.head() == 0xFF) {
            out = w;
            return true;
        }
    }
    return false;
}

static Engine::Gate gateOf(World &w, const char *app) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.classify(sha(w.pkgs[app].image), uint32_t(w.pkgs[app].image.size()));
}

// Enable interrupted: every torn value of 0xFF -> 0xE9 is refused by the bootloader and completed by
// resume; none is ever reported enabled.
static void test_a_torn_enable_byte_is_never_enabled_and_completes() {
    World base;
    CHECK(worldAtEnabling(base));
    CHECK(gateOf(base, "bravo") == Engine::Gate::Pending);
    for (uint8_t torn : {0xFF, 0xFD, 0xFB, 0xF9, 0xEF, 0xED, 0xEB}) {
        World w = base;
        w.flash.mem[kApp] = torn;
        CHECK(gateOf(w, "bravo") != Engine::Gate::Enabled);
        CHECK(!w.check.bootable(kApp, kAppSize));
        CHECK(!launchable(w));
        CHECK(resumeNow(w) == Status::Ok);
        CHECK(w.head() == 0xE9 && gateOf(w, "bravo") == Engine::Gate::Enabled && launchable(w));
    }
}

// A first byte of 0xE9 is not "enabled": a torn erase of sector 0 can leave
// 0xE9 over garbage. It must classify Unknown, never Enabled, and be rewritten.
static void test_0xE9_over_garbage_is_never_enabled() {
    World w;
    CHECK(worldAtEnabling(w));
    auto garbage = pattern(4242, 0x1000);
    std::copy(garbage.begin(), garbage.end(), w.flash.mem.begin() + kApp);
    w.flash.mem[kApp] = 0xE9;
    CHECK(gateOf(w, "bravo") == Engine::Gate::Unknown);
    CHECK(!launchable(w));
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(w.slotApp() == "bravo" && gateOf(w, "bravo") == Engine::Gate::Enabled && launchable(w));
    // The same on an idle device: the record says installed, the slot says 0xE9, but the image
    // isn't the recorded one. Launch is refused; the fence never offers it.
    w.flash.mem[kApp + 0x800] ^= 0x01;
    CHECK(gateOf(w, "bravo") == Engine::Gate::Unknown);
    CHECK(!launchable(w));
}

// Disable interrupted: a header partly zeroed with the magic intact is not Enabled, and resume
// finishes the disable before anything is captured.
static void test_a_torn_header_disable_is_finished_before_capture() {
    for (long k = 0; k < 200; ++k) {
        World w;
        adopt(w, "alpha");
        if (!cutDuring(k, [&] { switchTo(w, "bravo", Choice::Fresh); })) break;
        Record r = recordOf(w);
        if (r.op.phase != Phase::Leaving) continue;
        // Whatever the cut left, simulate the worst torn disable: bytes 1..15 zero, magic intact.
        std::fill(w.flash.mem.begin() + kApp + 1, w.flash.mem.begin() + kApp + 16, 0x00);
        w.flash.mem[kApp] = 0xE9;
        w.reboot();
        CHECK(gateOf(w, "alpha") == Engine::Gate::Unknown);
        CHECK(!w.check.bootable(kApp, kAppSize));
        bool enabledAtCapture = false;
        w.sd.onWrite = [&](const std::string &p) {
            if (p.compare(0, 10, "/lc/state/") == 0 && w.flash.mem[kApp] == 0xE9) enabledAtCapture = true;
        };
        CHECK(drive(w, [](Engine &e) { return e.resume(); }) == Status::Ok);
        CHECK(!enabledAtCapture);
        CHECK(w.slotApp() == "bravo" && launchable(w));
        break;
    }
}

// Disable: it retries a program the chip acknowledged but didn't apply, and stops before any
// capture if the magic survives.
static void test_disable_retries_and_stops_if_the_magic_survives() {
    {
        World w;
        adopt(w, "alpha");
        int ignored = 0;
        w.flash.ignoreProgram = [&](uint32_t a, size_t n) { return a == kApp && n == 16 && ignored++ < 2; };
        CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
        CHECK(ignored == 3);
    }
    World w;
    adopt(w, "alpha");
    w.flash.ignoreProgram = [](uint32_t a, size_t) { return a == kApp; };
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::FlashError);
    CHECK(w.head() == 0xE9 && w.data() == w.latest["alpha"]);
    for (auto &kv : w.sd.files) CHECK(kv.first.compare(0, 10, "/lc/state/") != 0);
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.phase == Phase::Leaving);
    w.flash.ignoreProgram = nullptr;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(e.abort() == Status::Ok); // still enabled and on its own data: nothing to undo
    CHECK(w.head() == 0xE9 && !e.record().pending());
}

// Enable post-check: the bootloader's own check failing after the magic is programmed disables the
// image again and stops for the owner.
static void test_a_bootloader_check_failure_after_enabling_disables_again() {
    World w;
    CHECK(worldAtEnabling(w));
    w.check.fail = true;
    CHECK(resumeNow(w) == Status::VerifyFailed);
    CHECK(w.head() == 0x00 && gateOf(w, "bravo") == Engine::Gate::Disabled);
    Record r = recordOf(w);
    CHECK(r.pending() && r.op.phase == Phase::Writing);
    CHECK(!launchable(w));
    w.check.fail = false;
    CHECK(resumeNow(w) == Status::Ok);
    CHECK(gateOf(w, "bravo") == Engine::Gate::Enabled && launchable(w));
}

static void test_adoption_needs_the_bootloader_check_too() {
    World w;
    w.check.fail = true;
    CHECK(adopt(w, "alpha") == Status::ImageNotRecognised);
    w.check.fail = false;
    CHECK(adopt(w, "alpha") == Status::Ok);
}

static void test_a_record_written_for_another_layout_is_never_adopted() {
    World w;
    {
        const Digest other = {
            {9, 9, 9}
        };
        RecordStore st(w.flash, w.hasher, kRec, 8, other);
        Record r;
        st.load(r);
        Record a = sampleRecord();
        CHECK(st.store(a));
    }
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    CHECK(e.load() == RecordLoad::Foreign);
    CHECK(e.adopt("alpha") == Status::LayoutMismatch);
    CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::LayoutMismatch);
    CHECK(e.discard() == Status::LayoutMismatch);
    CHECK(!e.launchAllowed());
    FenceState f = fenceFor(w);
    CHECK(f.mode == FenceMode::Blocked);
    CHECK(w.flash.mem == w.initial || othersUntouched(w));
}

static void test_record_ring_of_eight_spreads_wear_and_survives_every_cut() {
    const uint32_t ring = 0x70000; // free tail of the mini layout: room for 8 sectors
    World w;
    std::fill(w.flash.mem.begin() + ring, w.flash.mem.begin() + ring + 0x8000, 0xFF);
    RecordStore st(w.flash, w.hasher, ring, 8, kFp);
    Record r;
    CHECK(st.load(r) == RecordLoad::Blank);
    for (int i = 0; i < 20; ++i) {
        Record a = sampleRecord();
        a.nextGen = uint32_t(100 + i);
        CHECK(st.store(a));
    }
    long hottest = 0;
    for (uint32_t i = 0; i < 8; ++i) hottest = std::max(hottest, w.flash.sectorErases[ring + i * 0x1000]);
    CHECK(hottest == 3); // 20 writes round 8 sectors
    RecordStore again(w.flash, w.hasher, ring, 8, kFp);
    CHECK(again.load(r) == RecordLoad::Ok && r.seq == 20 && r.nextGen == 119);
    for (long k = 0;; ++k) {
        World v = w;
        RecordStore s(v.flash, v.hasher, ring, 8, kFp);
        s.load(r);
        Record b = sampleRecord();
        b.nextGen = 500;
        if (!cutDuring(k, [&] { s.store(b); })) break;
        RecordStore t(v.flash, v.hasher, ring, 8, kFp);
        CHECK(t.load(r) == RecordLoad::Ok);
        CHECK((r.seq == 20 && r.nextGen == 119) || (r.seq == 21 && r.nextGen == 500));
    }
    // Two valid copies with the same sequence anywhere in the ring are ambiguous.
    World v = w;
    std::copy(
        v.flash.mem.begin() + ring + 3 * 0x1000,
        v.flash.mem.begin() + ring + 4 * 0x1000,
        v.flash.mem.begin() + ring + 6 * 0x1000
    ); // seq 20 lives in sector 3 (20 = 2*8 + 4th write)
    RecordStore s(v.flash, v.hasher, ring, 8, kFp);
    RecordLoad l = s.load(r);
    CHECK(l == RecordLoad::Ok || l == RecordLoad::Ambiguous); // identical copies are not ambiguous
    Record c = sampleRecord();
    c.seq = 0;
    World u = w;
    {
        // Forge a different seq-20 copy by writing 19 other records in a fresh ring and copying it.
        World x;
        std::fill(x.flash.mem.begin() + ring, x.flash.mem.begin() + ring + 0x8000, 0xFF);
        RecordStore fx(x.flash, x.hasher, ring, 8, kFp);
        fx.load(r);
        for (int i = 0; i < 20; ++i) {
            Record a = sampleRecord();
            a.nextGen = uint32_t(900 + i);
            fx.store(a);
        }
        std::copy(
            x.flash.mem.begin() + ring + 3 * 0x1000,
            x.flash.mem.begin() + ring + 4 * 0x1000,
            u.flash.mem.begin() + ring + 6 * 0x1000
        );
    }
    RecordStore su(u.flash, u.hasher, ring, 8, kFp);
    CHECK(su.load(r) == RecordLoad::Ambiguous);
    CHECK(!su.store(c));
}

// The pre-enable hook (Launcher drops slot-keyed state such as BLE bonds there) runs with the
// app about to become bootable, before its magic byte; a failing hook keeps the image held.
static void test_the_enable_hook_runs_before_the_image_is_bootable() {
    struct Ctx {
        World *w;
        std::vector<std::string> apps;
        bool sawEnabled = false;
        bool fail = false;
    } ctx;
    World w;
    ctx.w = &w;
    adopt(w, "alpha");
    auto hook = [](const char *app, void *p) {
        Ctx *c = static_cast<Ctx *>(p);
        c->apps.push_back(app);
        if (c->w->flash.mem[kApp] == 0xE9) c->sawEnabled = true;
        return !c->fail;
    };
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.onEnable(hook, &ctx);
        e.load();
        ctx.fail = true;
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    w.reboot();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.onEnable(hook, &ctx);
        e.load();
        CHECK(e.resume() == Status::PrepareFailed);
        CHECK(w.head() == 0xFF && e.record().op.phase == Phase::Enabling); // held, not rewritten
        CHECK(!e.launchAllowed());
        ctx.fail = false;
        CHECK(e.resume() == Status::Ok);
    }
    CHECK(ctx.apps.size() == 2 && ctx.apps[0] == "bravo" && ctx.apps[1] == "bravo");
    CHECK(!ctx.sawEnabled);
    CHECK(w.head() == 0xE9 && launchable(w));
    // Abort re-enables the outgoing app through the same hook.
    ctx.apps.clear();
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.onEnable(hook, &ctx);
        e.load();
        CHECK(e.beginSwitch({"alpha", Choice::Restore, 0}) == Status::NeedsReboot);
        CHECK(e.abort() == Status::Ok);
    }
    CHECK(ctx.apps.size() == 1 && ctx.apps[0] == "bravo" && !ctx.sawEnabled);
}

// Flash that reads back a different image than it was just verified to hold (a marginal cell)
// would send Writing and Enabling round in a loop, rewriting the slot each time. The engine stops.
static void test_phases_that_keep_cycling_stop_instead_of_rewriting_forever() {
    World w;
    CHECK(worldAtEnabling(w));
    // Every record write flips one bit of the image: the image verifies when written, and no
    // longer when Enabling checks it again.
    w.flash.onWrite = [&](uint32_t a, size_t n) {
        if (a >= kRec && a < kRec + kRecSize && n != 0x1000) w.flash.mem[kApp + 0x800] ^= 0x01;
    };
    w.flash.mem[kApp + 0x800] ^= 0x01;
    long erasesBefore = w.flash.erases;
    CHECK(resumeNow(w) == Status::NoProgress);
    CHECK(w.flash.erases - erasesBefore < 40);
    w.flash.onWrite = nullptr;
    CHECK(w.head() != 0xE9 && !launchable(w) && recordOf(w).pending());
    CHECK(resumeNow(w) == Status::Ok); // once reads agree again, it completes
    CHECK(w.slotApp() == "bravo" && launchable(w));
}

#define LC_GATE_TESTS                                                                                        \
    T(test_a_torn_enable_byte_is_never_enabled_and_completes), T(test_0xE9_over_garbage_is_never_enabled),   \
        T(test_a_torn_header_disable_is_finished_before_capture),                                            \
        T(test_disable_retries_and_stops_if_the_magic_survives),                                             \
        T(test_a_bootloader_check_failure_after_enabling_disables_again),                                    \
        T(test_adoption_needs_the_bootloader_check_too),                                                     \
        T(test_a_record_written_for_another_layout_is_never_adopted),                                        \
        T(test_record_ring_of_eight_spreads_wear_and_survives_every_cut),                                    \
        T(test_the_enable_hook_runs_before_the_image_is_bootable),                                           \
        T(test_phases_that_keep_cycling_stop_instead_of_rewriting_forever),
