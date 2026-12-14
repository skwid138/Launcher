// Fence decisions for legacy Launcher paths (included by test_lifecycle.cpp).

static FenceState fenceFor(World &w, LayoutState state = LayoutState::Managed) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    RecordLoad rl = e.load();
    FenceState f;
    buildFence(f, state, w.layout, kPolicy, rl, e.record().pending(), e.launchAllowed());
    return f;
}

static void test_unmanaged_devices_keep_stock_behaviour() {
    World w;
    FenceState f = fenceFor(w, LayoutState::Unmanaged);
    CHECK(f.mode == FenceMode::Unmanaged);
    CHECK(fenceRangeWrite(f, kApp, 0x1000) && fenceRangeWrite(f, 0x8000, 0x1000));
    CHECK(fenceTableWrite(f) && fenceBootClear(f) && fenceInstall(f));
    CHECK(fenceBootSelect(f, 0x11) && fenceAutoLaunch(f, 0x11));
    CHECK(fenceBackupRead(f, kData, kDataSize));
    CHECK(fenceSdPathChange(f, "/lc/state/alpha/00000001.bin"));
}

static void test_managed_fence_protects_every_managed_and_resident_range() {
    World w;
    adopt(w, "alpha");
    FenceState f = fenceFor(w);
    CHECK(f.mode == FenceMode::Managed && f.launchOk && !f.pending);
    for (const Region &r : kMini) {
        bool protectedRole = r.role != Role::System || std::strcmp(r.label, "otadata") == 0;
        CHECK(fenceRangeWrite(f, r.offset, r.size) == !protectedRole);
        CHECK(fenceRangeWrite(f, r.offset + r.size - 1, 1) == !protectedRole); // last byte
    }
    CHECK(!fenceRangeWrite(f, 0x0, 0x1000));              // bootloader
    CHECK(!fenceRangeWrite(f, 0x8000, 0x1000));           // partition table
    CHECK(!fenceRangeWrite(f, 0xE000, 0x2000));           // otadata
    CHECK(fenceRangeWrite(f, 0x9000, 0x5000));            // NVS: Launcher's format NVS stays possible
    CHECK(fenceRangeWrite(f, 0x70000, 0x10000));          // the free tail
    CHECK(!fenceRangeWrite(f, kData - 0x1000, 0x2000));   // straddling into the data slot
    CHECK(!fenceRangeWrite(f, 0x70000 - 0x1000, 0x2000)); // straddling into the record
    CHECK(!fenceTableWrite(f) && !fenceBootClear(f) && !fenceInstall(f));
    CHECK(fenceBootSelect(f, 0x10)); // the resident
    CHECK(fenceBootSelect(f, 0x11)); // the managed app owns its data
    CHECK(fenceAutoLaunch(f, 0x11) && fenceAutoLaunch(f, 0x10) && fenceAutoLaunch(f, -1));
    CHECK(
        !fenceBackupRead(f, kData, kDataSize)
    ); // skwid138/cardputer-lab#77: legacy backup of the managed data
    CHECK(fenceBackupRead(f, 0x30000, 0x8000)); // the resident's data
}

static void test_a_pending_operation_stops_every_launch_of_the_managed_slot() {
    World w;
    adopt(w, "alpha");
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.beginSwitch({"bravo", Choice::Fresh, 0}) == Status::NeedsReboot);
    }
    FenceState f = fenceFor(w);
    CHECK(f.mode == FenceMode::Managed && f.pending && !f.launchOk);
    CHECK(!fenceAutoLaunch(f, 0x11) && !fenceAutoLaunch(f, 0x10) && !fenceAutoLaunch(f, -1));
    CHECK(!fenceBootSelect(f, 0x11));
    CHECK(fenceBootSelect(f, 0x10)); // the owner may still start the resident by hand
}

static void test_setup_and_damaged_records_fail_closed() {
    World w; // blank record
    FenceState f = fenceFor(w);
    CHECK(f.mode == FenceMode::Managed && f.needsSetup && !f.launchOk);
    CHECK(!fenceAutoLaunch(f, 0x11) && !fenceAutoLaunch(f, 0x10));
    CHECK(!fenceBootSelect(f, 0x11) && fenceBootSelect(f, 0x10));
    adopt(w, "alpha");
    saveNow(w);                      // more record writes than the first
    for (uint32_t i = 0; i < 8; ++i) // every written copy corrupt
        if (w.flash.mem[kRec + i * 0x1000] != 0xFF) w.flash.mem[kRec + i * 0x1000 + 30] ^= 0xFF;
    FenceState g = fenceFor(w);
    CHECK(g.mode == FenceMode::Blocked);
    CHECK(!fenceRangeWrite(g, 0x70000, 0x1000)); // nothing writes while blocked
    CHECK(!fenceRangeWrite(g, 0x9000, 0x1000));
    CHECK(!fenceBootSelect(g, 0x11) && fenceBootSelect(g, 0x10));
    CHECK(!fenceAutoLaunch(g, 0x10) && !fenceTableWrite(g) && !fenceInstall(g));
    CHECK(!fenceBackupRead(g, kData, kDataSize));
    // A table that claims to be managed but doesn't match the policy.
    World v;
    adopt(v, "alpha");
    FenceState h = fenceFor(v, LayoutState::Mismatch);
    CHECK(h.mode == FenceMode::Blocked && !h.launchOk);
    CHECK(!fenceBootSelect(h, 0x11) && !fenceRangeWrite(h, 0x9000, 0x1000));
}

static void test_an_uninitialised_fence_refuses() {
    FenceState f; // Unknown
    CHECK(
        !fenceRangeWrite(f, 0x9000, 0x1000) && !fenceTableWrite(f) && !fenceBootClear(f) && !fenceInstall(f)
    );
    CHECK(!fenceBootSelect(f, 0x10) && !fenceAutoLaunch(f, -1) && !fenceBackupRead(f, 0x9000, 0x1000));
    CHECK(!fenceSdPathChange(f, "/lc/state/x"));
}

static void test_the_file_manager_cannot_remove_saved_state() {
    World w;
    adopt(w, "alpha");
    FenceState f = fenceFor(w);
    CHECK(!fenceSdPathChange(f, "/lc/state/alpha/00000001.bin"));
    CHECK(!fenceSdPathChange(f, "/lc/state/alpha"));
    CHECK(!fenceSdPathChange(f, "/lc/state"));
    CHECK(!fenceSdPathChange(f, "/LC/State/alpha/00000001.json")); // FAT ignores case
    CHECK(!fenceSdPathChange(f, "/lc"));
    CHECK(!fenceSdPathChange(f, "/lc/"));
    CHECK(!fenceSdPathChange(f, "//lc/state/x"));
    CHECK(fenceSdPathChange(f, "/lc/pkg/alpha/manifest.json")); // the owner manages packages
    CHECK(fenceSdPathChange(f, "/lcx/state"));
    CHECK(fenceSdPathChange(f, "/downloads/fw.bin"));
}

// Lab model: clearing otadata boots ota_0, and a soft reset bypasses Launcher's countdown. The
// gate that holds on any reset is the image itself: whenever the record has an operation
// pending, the managed image is never enabled unless it is still the outgoing app on its own
// data (Leaving, before the disable lands).
static void test_the_image_gate_holds_on_every_cut_whatever_boots() {
    auto steps = scenario();
    long checked = 0;
    for (size_t i = 0; i < 3; ++i) {
        const World base = worldBefore(i);
        for (long k = 0;; ++k) {
            World w = base;
            if (!cutDuring(k, [&] { steps[i].run(w); })) break;
            w.reboot();
            ++checked;
            Record r = recordOf(w);
            if (!r.pending() || w.head() != 0xE9) continue;
            // Before the disable lands, the outgoing app on its own untouched data; once enabling,
            // the target, already recorded as the owner of the data it is on.
            bool outgoingOnOwnData = r.op.phase == Phase::Leaving &&
                                     w.slotApp() == std::string(r.op.outgoing.s) &&
                                     w.data() == base.latest.at(r.op.outgoing.s);
            bool targetOwnsData = r.op.phase == Phase::Enabling &&
                                  w.slotApp() == std::string(r.op.target.s) &&
                                  r.data.state == DataState::Owned && r.data.owner == r.op.target;
            CHECK(outgoingOnOwnData || targetOwnsData);
        }
    }
    CHECK(checked > 0);
}

#define LC_GUARD_TESTS                                                                                       \
    T(test_unmanaged_devices_keep_stock_behaviour),                                                          \
        T(test_managed_fence_protects_every_managed_and_resident_range),                                     \
        T(test_a_pending_operation_stops_every_launch_of_the_managed_slot),                                  \
        T(test_setup_and_damaged_records_fail_closed), T(test_an_uninitialised_fence_refuses),               \
        T(test_the_file_manager_cannot_remove_saved_state),                                                  \
        T(test_the_image_gate_holds_on_every_cut_whatever_boots),
