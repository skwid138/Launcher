// Saved generations: a number is used once, and a save never writes over or removes a file that
// was already on the card, whatever the card's queries answer (included by test_lifecycle.cpp
// after test_lifecycle_review.inc, whose VecSource it uses).
//
// On the device exists() is fopen-based: an I/O error, a full descriptor table or a failed
// allocation all read as "absent". A listing is only as good as the directory FatFs reads. So the
// store refuses a number that a complete listing shows taken (or that it can't list), creates
// files exclusively besides (as open(O_CREAT | O_EXCL), which FatFs turns into FA_CREATE_NEW),
// and removes only files it created itself.

namespace {
// No sidecar on the card names a copy that is gone.
bool noLoneSidecar(const World &w) {
    for (const auto &kv : w.sd.files) {
        const std::string &p = kv.first;
        if (p.compare(0, 10, "/lc/state/") == 0 && p.size() > 5 && p.compare(p.size() - 5, 5, ".json") == 0 &&
            !w.sd.files.count(p.substr(0, p.size() - 5) + ".bin"))
            return false;
    }
    return true;
}

// The record's latest mark for `app` ({0} when there is none).
GenRef markOf(World &w, const char *app) {
    Record r = recordOf(w);
    for (const LatestMark &m : r.marks)
        if (m.app.equals(app)) return m.gen;
    return GenRef{0, Digest{}};
}

bool sameMark(const GenRef &a, const GenRef &b) { return a.gen == b.gen && a.sha == b.sha; }

uint32_t highestOnCard(const Files &files) {
    uint32_t top = 0;
    for (const auto &kv : files) {
        const std::string base = kv.first.substr(kv.first.rfind('/') + 1);
        top = std::max<uint32_t>(top, uint32_t(std::strtoul(base.substr(0, 8).c_str(), nullptr, 16)));
    }
    return top;
}

bool inState(const std::string &p) { return p.compare(0, 10, "/lc/state/") == 0; }

// Data with its digest, as the engine hands it to the store.
struct NewData {
    std::vector<uint8_t> bytes;
    Digest digest;
    explicit NewData(uint32_t seed) : bytes(pattern(seed, kDataSize)), digest(sha(bytes)) {}
};

Status writeAt(World &w, uint32_t gen, const NewData &d) {
    Format f;
    f.set("alpha-lfs-1");
    Library lib(w.sd, w.hasher);
    VecSource src(d.bytes);
    return lib.writeGeneration("alpha", gen, f, w.layout.data, src, d.digest, w.session);
}
} // namespace

// ---------------------------------------------------------------- the store

// exists() answering "absent" for files that are there never lets the store write over them: a
// saved pair, its copy alone, or its sidecar alone keeps the number, and nothing is written.
static void test_a_copy_exists_cannot_see_is_never_written_over() {
    for (int kept = 0; kept < 3; ++kept) { // both files, the copy alone, the sidecar alone
        World w;
        adopt(w, "alpha");
        const uint32_t g = saveNow(w);
        if (kept == 1) w.sd.files.erase(genFile("alpha", g, ".json"));
        if (kept == 2) w.sd.files.erase(genFile("alpha", g, ".bin"));
        const Files before = stateFiles(w);
        w.sd.blindExists = inState;
        int writes = 0;
        w.sd.onWrite = [&](const std::string &) { ++writes; };
        CHECK(writeAt(w, g, NewData(4242)) == Status::CaptureFailed);
        CHECK(stateFiles(w) == before);
        CHECK_EQ(writes, 0);
    }
}

// A name that a listing misses (a directory view that reads as complete but is not) and exists()
// can't see is still never written over: the create itself is exclusive, and a refused create
// leaves the name alone. Only the store's own new copy is removed again.
static void test_a_copy_a_listing_misses_is_never_written_over_or_removed() {
    for (int kept = 0; kept < 3; ++kept) { // both files, the copy alone, the sidecar alone
        World w;
        adopt(w, "alpha");
        const uint32_t g = saveNow(w);
        if (kept == 1) w.sd.files.erase(genFile("alpha", g, ".json"));
        if (kept == 2) w.sd.files.erase(genFile("alpha", g, ".bin"));
        const Files before = stateFiles(w);
        const std::string bin = genFile("alpha", g, ".bin"), side = genFile("alpha", g, ".json");
        auto hidden = [bin, side](const std::string &p) { return p == bin || p == side; };
        w.sd.blindExists = hidden;
        w.sd.hideFromList = hidden;
        CHECK(writeAt(w, g, NewData(4242)) == Status::CaptureFailed);
        CHECK(stateFiles(w) == before);
    }
}

// A listing that fails tells nothing about what is on the card: the save stops before writing
// anything, the latest mark stays, and once the card lists again the next save goes ahead.
static void test_a_failed_listing_never_authorizes_a_new_copy() {
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    w.run("alpha", 2);
    const Files before = stateFiles(w);
    const GenRef mark = markOf(w, "alpha");
    int writes = 0;
    w.sd.onWrite = [&](const std::string &) { ++writes; };
    w.sd.failList = [](const std::string &d) { return d == "/lc/state/alpha"; };
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        uint32_t gen = 0;
        CHECK(e.save(gen) == Status::CaptureFailed && gen == 0);
    }
    CHECK_EQ(writes, 0);
    CHECK(stateFiles(w) == before && sameMark(markOf(w, "alpha"), mark));
    w.sd.failList = nullptr;
    const uint32_t next = saveNow(w);
    CHECK(next > g && verifiedCopyIs(w, "alpha", next, w.latest["alpha"]) && allKept(w, before));
}

// A save undone after its sidecar was written (here: the sidecar can't be read back) removes the
// sidecar first, and its copy only once a listing shows the sidecar gone. A sidecar the card won't
// remove keeps its copy: a sidecar without its copy would name a saved state that is gone.
static void test_an_undone_save_never_leaves_a_sidecar_without_its_copy() {
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    const Files before = stateFiles(w);
    auto newSidecar = [&](const std::string &p) {
        return p.size() > 5 && p.compare(p.size() - 5, 5, ".json") == 0 && p != genFile("alpha", g, ".json");
    };
    w.sd.failRead = newSidecar;
    w.sd.failRemove = newSidecar;
    CHECK(writeAt(w, g + 1, NewData(4242)) == Status::CaptureFailed);
    CHECK(allKept(w, before) && noLoneSidecar(w));
    CHECK(onCard(w, "alpha", g + 1, ".bin") && onCard(w, "alpha", g + 1, ".json"));
    w.sd.failRemove = nullptr; // now the sidecar goes, then the copy
    CHECK(writeAt(w, g + 2, NewData(4243)) == Status::CaptureFailed);
    CHECK(!onCard(w, "alpha", g + 2, ".bin") && !onCard(w, "alpha", g + 2, ".json"));
    CHECK(allKept(w, before) && noLoneSidecar(w));
}

// ---------------------------------------------------------------- the engine

// A record older than the card (a restored flash backup) hands out numbers the card already holds,
// and here exists() can't see the card's files. The next number comes from a listing, not from
// exists(): the save takes a number above everything on the card and overwrites nothing. If that
// listing fails too, the store's own listing still refuses the taken number; the attempt fails
// with every copy and the mark intact, and the next save goes above.
static void test_a_stale_number_with_failing_queries_never_overwrites_a_copy() {
    for (int listingFails = 0; listingFails < 2; ++listingFails) {
        World w;
        adopt(w, "alpha");
        w.reboot();
        const auto snapshot = w.flash.mem; // a full flash backup right after setup
        w.run("alpha", 2);
        saveNow(w);
        w.run("alpha", 3);
        saveNow(w);
        w.flash.mem = snapshot; // the backup is restored; the card keeps its copies
        w.latest["alpha"] = w.data();
        w.initial = w.flash.mem;
        w.reboot();
        const Files before = stateFiles(w);
        const uint32_t top = highestOnCard(before);
        CHECK(top >= 2);
        w.sd.blindExists = inState;
        int listings = 0;
        if (listingFails) w.sd.failList = [&](const std::string &) { return ++listings == 1; };
        uint32_t gen = 0;
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            const Status s = e.save(gen);
            CHECK(s == (listingFails ? Status::CaptureFailed : Status::Ok));
        }
        CHECK(allKept(w, before));
        if (listingFails) {
            CHECK(gen == 0 && markOf(w, "alpha").gen == 0);
            w.sd.failList = nullptr;
            w.sd.blindExists = nullptr;
            gen = saveNow(w);
            CHECK(allKept(w, before));
        }
        CHECK(gen > top && verifiedCopyIs(w, "alpha", gen, w.latest["alpha"]));
        CHECK(markOf(w, "alpha").gen == gen);
    }
}

// A create that fails may still have made an entry, and the device can't tell. The store leaves
// that name alone (it could be a file a listing missed), the number is never used again, and the
// empty file is an unfinished copy the owner can prune (an empty sidecar is a leftover that is
// never a saved state).
static void test_an_uncertain_create_leaves_the_name_alone() {
    for (int which = 0; which < 2; ++which) { // the copy's create, or the sidecar's
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.run("alpha", 2);
        const Files before = stateFiles(w);
        const GenRef mark = markOf(w, "alpha");
        const std::string ext = which ? ".json" : ".bin";
        std::string stray;
        w.sd.strayCreate = [&](const std::string &p) {
            if (p.size() < ext.size() || p.compare(p.size() - ext.size(), ext.size(), ext) != 0) return false;
            stray = p;
            return true;
        };
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            uint32_t gen = 0;
            CHECK(e.save(gen) == Status::CaptureFailed && gen == 0);
        }
        w.sd.strayCreate = nullptr;
        CHECK(allKept(w, before) && sameMark(markOf(w, "alpha"), mark));
        CHECK(w.sd.files.count(stray) == 1 && w.sd.files[stray].empty());
        const std::string own = stray.substr(0, stray.size() - ext.size()) + (which ? ".bin" : ".json");
        CHECK(w.sd.files.count(own) == 0); // nothing of its own is left
        const std::string name = stray.substr(stray.rfind('/') + 1, 8);
        const uint32_t tried = uint32_t(std::strtoul(name.c_str(), nullptr, 16));
        const uint32_t next = saveNow(w);
        CHECK(next > tried && verifiedCopyIs(w, "alpha", next, w.latest["alpha"]));
        CHECK(w.sd.files.count(stray) == 1 && w.sd.files[stray].empty() && allKept(w, before));
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        std::vector<PrunePlan> plans;
        CHECK(
            PruneMechanicsTest::run(e, appIds({"alpha"}), 8, ask, &a, plans) ==
            (which ? Status::Ok : Status::Declined)
        );
        if (!which) {
            CHECK(a.shown.size() == 1 && a.shown[0].items.size() == 1);
            if (a.shown.size() == 1 && a.shown[0].items.size() == 1) {
                const PruneItem &i = a.shown[0].items[0];
                CHECK(i.gen == tried && i.unfinished && i.size == 0);
            }
        }
    }
}

// The record's counter holds the next generation number. 0 means "no capture", and issuing
// ffffffff would wrap the counter to 0, so no number is left above a card file numbered fffffffe
// or ffffffff (in any case: FAT matches names ignoring case). A save and a switch away then refuse
// before writing anything, also at every resume, and the record keeps its counter (in memory too:
// the device keeps one engine for the whole boot). Abort works, and once the file is gone both go
// ahead under the record's own next number.
static void test_a_number_at_the_top_of_the_card_refuses_before_writing() {
    const char *const names[] = {"ffffffff.bin", "FFFFFFFF.BIN", "FFFFFFFF.JSON", "fffffffe.bin"};
    for (const char *name : names) {
        for (int resolve = 0; resolve < 2; ++resolve) { // abort, then save; or resume the switch
            World w;
            adopt(w, "alpha");
            saveNow(w);
            w.run("alpha", 2);
            const std::string planted = std::string("/lc/state/alpha/") + name;
            w.sd.files[planted] = {};
            w.sd.settle();
            Files before = stateFiles(w);
            const GenRef mark = markOf(w, "alpha");
            const uint32_t next = recordOf(w).nextGen;
            int sdWrites = 0, flashWrites = 0;
            w.sd.onWrite = [&](const std::string &) { ++sdWrites; };
            w.flash.onWrite = [&](uint32_t, size_t) { ++flashWrites; };
            {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                e.load();
                uint32_t gen = 0;
                CHECK(e.save(gen) == Status::GenerationsExhausted && gen == 0);
                CHECK(e.record().nextGen == next);
            }
            CHECK_EQ(sdWrites, 0);
            CHECK_EQ(flashWrites, 0);
            w.flash.onWrite = nullptr;
            CHECK(stateFiles(w) == before && sameMark(markOf(w, "alpha"), mark));
            // A switch away needs a copy of version 2 first.
            CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::GenerationsExhausted);
            CHECK(resumeNow(w) == Status::GenerationsExhausted);
            CHECK_EQ(sdWrites, 0);
            CHECK(stateFiles(w) == before && recordOf(w).nextGen == next);
            CHECK(w.data() == w.latest["alpha"]);
            w.sd.onWrite = nullptr;
            w.sd.files.erase(planted);
            before.erase(planted);
            if (!resolve) {
                {
                    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
                    e.load();
                    CHECK(e.abort() == Status::Ok);
                }
                CHECK(launchable(w) && w.slotApp() == "alpha" && w.data() == w.latest["alpha"]);
                const uint32_t g = saveNow(w);
                CHECK(g == next && verifiedCopyIs(w, "alpha", g, w.latest["alpha"]));
            } else {
                const std::vector<uint8_t> alphaV2 = w.latest["alpha"];
                CHECK(resumeNow(w) == Status::NeedsReboot);
                w.reboot();
                CHECK(resumeNow(w) == Status::Ok && w.slotApp() == "bravo");
                CHECK(verifiedCopyIs(w, "alpha", next, alphaV2) && markOf(w, "alpha").gen == next);
            }
            CHECK(allKept(w, before));
        }
    }
}

// The last number the counter can issue is fffffffe. A card file numbered fffffffd moves the
// counter there: the next save takes fffffffe, and every later save or switch away refuses before
// writing, also once that file is gone, as a number once issued is never issued again.
static void test_the_generation_counter_never_wraps() {
    World w;
    adopt(w, "alpha");
    w.run("alpha", 2);
    const std::string planted = "/lc/state/alpha/fffffffd.bin";
    w.sd.makeDirs("/lc/state/alpha");
    w.sd.files[planted] = {};
    w.sd.settle();
    CHECK(saveNow(w) == 0xFFFFFFFEu);
    CHECK(recordOf(w).nextGen == 0xFFFFFFFFu);
    w.sd.files.erase(planted);
    w.run("alpha", 3);
    const Files before = stateFiles(w);
    const GenRef mark = markOf(w, "alpha");
    int sdWrites = 0;
    w.sd.onWrite = [&](const std::string &) { ++sdWrites; };
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        uint32_t gen = 0;
        CHECK(e.save(gen) == Status::GenerationsExhausted && gen == 0);
        CHECK(e.record().nextGen == 0xFFFFFFFFu);
    }
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::GenerationsExhausted);
    CHECK_EQ(sdWrites, 0);
    CHECK(stateFiles(w) == before && sameMark(markOf(w, "alpha"), mark));
    CHECK(recordOf(w).nextGen == 0xFFFFFFFFu && w.data() == w.latest["alpha"]);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(e.abort() == Status::Ok);
    }
    CHECK(launchable(w) && w.slotApp() == "alpha");
}

// ---------------------------------------------------------------- fault search

// Every fault while saving, with saved copies already on the card (the latest among them):
//   cut        the power is cut before the k-th SD or flash step, with and without SD revert of
//              the session's writes
//   create     the k-th create or write of the new files fails without a cut: nothing made, an
//              empty entry made, or the k-th chunk or the close failing; each also with the card
//              refusing to remove the new number's files afterwards
//   listing    the k-th directory listing fails
// After each: every file that was on the card is unchanged; the latest mark is the old one or
// names the new data; no sidecar is left without its copy (but an empty entry whose create
// failed); and a save once the card behaves writes the new data under a number no file on the
// card had, with every old file still unchanged.
static void test_every_fault_while_saving_keeps_every_saved_copy() {
    World base;
    adopt(base, "alpha");
    saves(base, "alpha", 2, 4); // three saved copies; the newest is the latest
    base.run("alpha", 5);
    base.reboot();
    const Files before = stateFiles(base);
    const GenRef mark0 = markOf(base, "alpha");
    CHECK(before.size() == 6 && mark0.gen != 0);
    const Digest fresh = sha(base.data());

    auto settled = [&](World &w, bool strayAllowed, std::string &why) {
        std::string which;
        if (!allKept(w, before, &which)) return why = "changed or removed " + which, false;
        const GenRef m = markOf(w, "alpha");
        if (!sameMark(m, mark0) && !(m.sha == fresh && !before.count(genFile("alpha", m.gen, ".bin"))))
            return why = "the latest mark names neither the old copy nor the new data", false;
        for (const auto &kv : w.sd.files) {
            const std::string &p = kv.first;
            if (!inState(p) || p.size() < 5 || p.compare(p.size() - 5, 5, ".json") != 0) continue;
            if (w.sd.files.count(p.substr(0, p.size() - 5) + ".bin")) continue;
            if (!(strayAllowed && kv.second.empty())) return why = "a sidecar without its copy: " + p, false;
        }
        return true;
    };
    auto retryFinishes = [&](World &w, std::string &why) {
        w.sd.failWrite = w.sd.strayCreate = w.sd.failRemove = w.sd.failList = nullptr;
        w.sd.failChunk = nullptr;
        const Files card = stateFiles(w);
        const bool alreadySaved = markOf(w, "alpha").sha == fresh &&
                                  verifiedCopyIs(w, "alpha", markOf(w, "alpha").gen, w.data());
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        uint32_t gen = 0;
        const Status s = e.save(gen);
        if (s != Status::Ok) return why = std::string("retry: ") + statusText(s), false;
        const bool reused =
            card.count(genFile("alpha", gen, ".bin")) || card.count(genFile("alpha", gen, ".json"));
        if (reused && !alreadySaved) return why = "the retry used a number already on the card", false;
        if (!verifiedCopyIs(w, "alpha", gen, w.data()) || markOf(w, "alpha").gen != gen)
            return why = "the retry's copy is not the latest verified copy of the data", false;
        std::string which;
        if (!allKept(w, before, &which)) return why = "the retry changed " + which, false;
        return true;
    };
    auto runSave = [](World &w) {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        uint32_t gen = 0;
        return e.save(gen);
    };
    auto fail = [&](const char *kind, long k, int variant, const std::string &why) {
        CHECK(!"a fault while saving lost or changed a file, or the retry did not finish");
        std::fprintf(stderr, "    %s k=%ld variant=%d: %s\n", kind, k, variant, why.c_str());
    };

    long cuts = 0, creates = 0, listings = 0;
    for (long k = 0;; ++k) {
        bool any = false;
        for (int revert = 0; revert < 2; ++revert) {
            World w = base;
            w.sd.settle();
            if (!cutDuring(k, [&] { runSave(w); })) break;
            any = true;
            ++cuts;
            w.reboot(revert);
            std::string why;
            if (!settled(w, false, why) || !retryFinishes(w, why)) return fail("cut", k, revert, why);
        }
        if (!any) break;
    }
    // Faults at the creates: per new file, nothing made (k = 0), an empty entry (k = 1), or the
    // (k - 2)-th chunk or the close failing; each with removals working, then refused.
    for (int file = 0; file < 2; ++file) {
        const char *ext = file ? ".json" : ".bin";
        auto isNew = [&, ext](const std::string &p) {
            return inState(p) && !before.count(p) && p.size() > std::strlen(ext) &&
                   p.compare(p.size() - std::strlen(ext), std::strlen(ext), ext) == 0;
        };
        for (long k = 0;; ++k) {
            bool fired = false;
            for (int refuseRemoval = 0; refuseRemoval < 2; ++refuseRemoval) {
                World w = base;
                fired = false;
                if (k == 0) w.sd.failWrite = [&](const std::string &p) { return isNew(p) && (fired = true); };
                if (k == 1)
                    w.sd.strayCreate = [&](const std::string &p) { return isNew(p) && (fired = true); };
                if (k >= 2)
                    w.sd.failChunk = [&](const std::string &p, size_t c) {
                        return isNew(p) && long(c) == k - 2 && (fired = true);
                    };
                if (refuseRemoval)
                    w.sd.failRemove = [&](const std::string &p) { return inState(p) && !before.count(p); };
                const Status s = runSave(w);
                if (!fired) break;
                ++creates;
                std::string why;
                if (s != Status::CaptureFailed) why = std::string("reported ") + statusText(s);
                if (!why.empty() || !settled(w, k == 1 && file == 1, why) || !retryFinishes(w, why))
                    return fail(ext, k, refuseRemoval, why);
            }
            if (!fired) break;
        }
    }
    for (long k = 1;; ++k) {
        World w = base;
        long n = 0;
        w.sd.failList = [&](const std::string &) { return ++n == k; };
        const Status s = runSave(w);
        if (n < k) break;
        ++listings;
        std::string why;
        if (s != Status::Ok && s != Status::CaptureFailed) why = std::string("reported ") + statusText(s);
        if (!why.empty() || !settled(w, false, why) || !retryFinishes(w, why))
            return fail("listing", k, 0, why);
    }
    std::printf("    saving: %ld cuts, %ld create faults, %ld listing faults\n", cuts, creates, listings);
}

#define LC_GENERATION_TESTS                                                                                  \
    T(test_a_copy_exists_cannot_see_is_never_written_over),                                                  \
        T(test_a_copy_a_listing_misses_is_never_written_over_or_removed),                                    \
        T(test_a_failed_listing_never_authorizes_a_new_copy),                                                \
        T(test_an_undone_save_never_leaves_a_sidecar_without_its_copy),                                      \
        T(test_a_stale_number_with_failing_queries_never_overwrites_a_copy),                                 \
        T(test_an_uncertain_create_leaves_the_name_alone),                                                   \
        T(test_a_number_at_the_top_of_the_card_refuses_before_writing),                                      \
        T(test_the_generation_counter_never_wraps),                                                          \
        T(test_every_fault_while_saving_keeps_every_saved_copy),
