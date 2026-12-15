// Prune: the owner's confirmation and what a partly failed prune reports (included by
// test_lifecycle.cpp). The fault searches over prune are in test_lifecycle_faults.inc.

static std::vector<uint32_t> saves(World &w, const char *app, uint32_t from, uint32_t to) {
    std::vector<uint32_t> g;
    for (uint32_t v = from; v <= to; ++v) {
        w.run(app, v);
        g.push_back(saveNow(w));
    }
    return g;
}

static bool onCard(World &w, const char *app, uint32_t gen, const char *ext) {
    return w.sd.files.count(genFile(app, gen, ext)) == 1;
}

static bool savedState(World &w, const char *app, uint32_t gen) {
    Library lib(w.sd, w.hasher);
    Generation g;
    return lib.verifyGeneration(app, gen, w.layout.data, g) == Status::Ok;
}

// Declining removes nothing and writes nothing; the list shown is exactly what would go, with
// sizes; confirming removes exactly that; with nothing to remove the owner is not asked.
static void test_prune_removes_nothing_unless_the_owner_confirms_the_list() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
    const uint32_t loose = g[3] + 9;
    w.sd.files[genFile("alpha", loose, ".bin")] = pattern(4, 3000); // a failed attempt
    w.sd.settle();
    const auto before = w.sd.files;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    Asked a;
    std::vector<PrunePlan> plans;
    Status s = Status::Ok;
    CHECK(!cutDuring(0, [&] {
        s = PruneMechanicsTest::run(e, appIds({"alpha", "bravo"}), 2, ask, &a, plans);
    }));
    CHECK(s == Status::Declined && a.calls == 1 && w.sd.files == before);
    CHECK(a.shown.size() == 1 && a.shown[0].app.equals("alpha") && a.shown[0].items.size() == 3);
    if (a.shown.size() == 1 && a.shown[0].items.size() == 3) {
        const std::vector<PruneItem> &it = a.shown[0].items;
        CHECK(it[0].gen == g[0] && it[1].gen == g[1] && it[2].gen == loose);
        CHECK(!it[0].unfinished && !it[1].unfinished && it[2].unfinished);
        CHECK(it[0].size == kDataSize && it[1].size == kDataSize && it[2].size == 3000);
        CHECK(it[0].sha == sha(w.sd.files[genFile("alpha", g[0], ".bin")]));
        for (const PruneItem &i : it) CHECK(i.result == PruneResult::NotTried);
    }
    for (const PrunePlan &p : plans)
        for (const PruneItem &i : p.items) CHECK(i.result == PruneResult::NotTried);

    a.answer = true;
    CHECK(
        PruneMechanicsTest::run(e, appIds({"alpha", "bravo"}), 2, ask, &a, plans) == Status::Ok &&
        a.calls == 2
    );
    CHECK(!onCard(w, "alpha", g[0], ".bin") && !onCard(w, "alpha", g[0], ".json"));
    CHECK(!onCard(w, "alpha", g[1], ".bin") && !onCard(w, "alpha", loose, ".bin"));
    CHECK(savedState(w, "alpha", g[2]) && savedState(w, "alpha", g[3]));
    for (const PrunePlan &p : plans)
        for (const PruneItem &i : p.items) CHECK(i.result == PruneResult::Removed);

    CHECK(
        PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::Ok && plans.empty() &&
        a.calls == 2
    );
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, nullptr, nullptr, plans) == Status::BadRequest);
}

// The screen: Cancel first, then the one line that confirms, then the list; the outcome lists
// every confirmed copy still on the card and why.
static void test_prune_screens_confirm_only_on_the_remove_line() {
    CHECK(!pruneConfirmed(-1) && !pruneConfirmed(0) && pruneConfirmed(1));
    CHECK(!pruneConfirmed(2) && !pruneConfirmed(3) && !pruneConfirmed(-2));
    char t[16];
    sizeText(512, t, sizeof t);
    CHECK(std::strcmp(t, "512 B") == 0);
    sizeText(1024, t, sizeof t);
    CHECK(std::strcmp(t, "1 KB") == 0);
    sizeText(1025, t, sizeof t);
    CHECK(std::strcmp(t, "2 KB") == 0);
    sizeText(1024 * 1024, t, sizeof t);
    CHECK(std::strcmp(t, "1.0 MB") == 0);
    sizeText(1024 * 1024 + 1, t, sizeof t);
    CHECK(std::strcmp(t, "1.1 MB") == 0);

    std::vector<PrunePlan> plans(2);
    plans[0].app.set("alpha");
    plans[0].items = {
        {3,    1024 * 1024, Digest{}, false, PruneResult::NotTried},
        {0x1c, 3000,        Digest{}, true,  PruneResult::NotTried}
    };
    plans[1].app.set("bravo");
    plans[1].items = {
        {5, 2048, Digest{}, false, PruneResult::NotTried},
        {6, 2048, Digest{}, false, PruneResult::NotTried},
        {7, 2048, Digest{}, false, PruneResult::NotTried}
    };
    std::vector<PruneLine> l = pruneConfirmLines(plans);
    CHECK(l.size() == 7);
    if (l.size() == 7) {
        CHECK(std::strcmp(l[0].label, "Cancel") == 0);
        CHECK(std::strcmp(l[kPruneRemoveLine].label, "Remove 5 copies, 1.1 MB") == 0);
        CHECK(std::strcmp(l[2].label, "alpha 00000003 1.0 MB") == 0);
        CHECK(std::strcmp(l[3].label, "alpha 0000001c unfinished 3 KB") == 0);
        CHECK(std::strcmp(l[6].label, "bravo 00000007 2 KB") == 0);
    }
    std::vector<PrunePlan> one(1, plans[1]);
    one[0].items.resize(1);
    CHECK(std::strcmp(pruneConfirmLines(one)[kPruneRemoveLine].label, "Remove 1 copy, 2 KB") == 0);

    plans[0].items[0].result = PruneResult::Removed;
    plans[0].items[1].result = PruneResult::Failed;
    plans[1].items[0].result = PruneResult::FileLeft;
    plans[1].items[1].result = PruneResult::Changed;
    size_t removed = 9;
    uint64_t freed = 9;
    l = pruneOutcomeLines(plans, removed, freed);
    CHECK(removed == 1 && freed == 1024 * 1024 && l.size() == 4);
    if (l.size() == 4) {
        CHECK(std::strcmp(l[0].label, "alpha 0000001c unfinished 3 KB: remove failed, kept") == 0);
        CHECK(std::strcmp(l[1].label, "bravo 00000005 2 KB: file left, retry") == 0);
        CHECK(std::strcmp(l[2].label, "bravo 00000006 2 KB: changed, kept") == 0);
        CHECK(std::strcmp(l[3].label, "bravo 00000007 2 KB: not tried, kept") == 0);
    }
}

// Two apps: a removal the card refuses stops the prune there; each copy reports what the card
// holds, the latest copies stay, and a retry (planned afresh) finishes.
static void test_prune_stops_at_a_failed_removal_and_a_retry_finishes() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> a = saves(w, "alpha", 2, 4);
    CHECK(switchTo(w, "bravo", Choice::Fresh) == Status::Ok);
    std::vector<uint32_t> b = saves(w, "bravo", 2, 3);
    w.sd.failRemove = [&](const std::string &p) { return p == genFile("alpha", a[1], ".json"); };
    Asked ask1;
    ask1.answer = true;
    std::vector<PrunePlan> plans;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(
            PruneMechanicsTest::run(e, appIds({"alpha", "bravo"}), 1, ask, &ask1, plans) ==
            Status::PruneIncomplete
        );
    }
    CHECK(plans.size() == 2 && plans[0].items.size() == 2 && plans[1].items.size() == 1);
    if (plans.size() == 2 && plans[0].items.size() == 2 && plans[1].items.size() == 1) {
        CHECK(plans[0].items[0].gen == a[0] && plans[0].items[0].result == PruneResult::Removed);
        CHECK(plans[0].items[1].gen == a[1] && plans[0].items[1].result == PruneResult::Failed);
        CHECK(plans[1].items[0].gen == b[0] && plans[1].items[0].result == PruneResult::NotTried);
    }
    CHECK(!onCard(w, "alpha", a[0], ".bin") && savedState(w, "alpha", a[1]) && savedState(w, "bravo", b[0]));
    CHECK(verifiedCopyIs(w, "alpha", a[2], w.latest["alpha"]));
    CHECK(verifiedCopyIs(w, "bravo", b[1], w.latest["bravo"]));
    size_t removed = 0;
    uint64_t freed = 0;
    std::vector<PruneLine> l = pruneOutcomeLines(plans, removed, freed);
    CHECK(removed == 1 && l.size() == 2);

    w.sd.failRemove = nullptr;
    Asked ask2;
    ask2.answer = true;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha", "bravo"}), 1, ask, &ask2, plans) == Status::Ok);
    CHECK(ask2.shown.size() == 2 && ask2.shown[0].items.size() == 1 && ask2.shown[0].items[0].gen == a[1]);
    CHECK(!onCard(w, "alpha", a[1], ".bin") && !onCard(w, "bravo", b[0], ".bin"));
    CHECK(verifiedCopyIs(w, "alpha", a[2], w.latest["alpha"]));
    CHECK(verifiedCopyIs(w, "bravo", b[1], w.latest["bravo"]));
}

// A card that reports a removal done but keeps the file: never reported as removed. With the
// sidecar gone the copy is no longer a saved state and comes back as an unfinished copy.
static void test_a_removal_the_card_does_not_carry_out_is_never_reported() {
    for (int which = 0; which < 2; ++which) {
        World w;
        adopt(w, "alpha");
        std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
        const std::string stale = genFile("alpha", g[0], which ? ".bin" : ".json");
        w.sd.staleRemove = [&](const std::string &p) { return p == stale; };
        std::vector<PrunePlan> plans;
        size_t removed = 0;
        {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            CHECK(pruneApp(e, "alpha", 2, removed, &plans) == Status::PruneIncomplete && removed == 0);
        }
        CHECK(plans.size() == 1 && plans[0].items.size() == 2);
        if (plans.size() != 1 || plans[0].items.size() != 2) continue;
        CHECK(plans[0].items[0].result == (which ? PruneResult::FileLeft : PruneResult::Failed));
        CHECK(plans[0].items[1].result == PruneResult::NotTried && savedState(w, "alpha", g[1]));
        CHECK(onCard(w, "alpha", g[0], ".bin") && onCard(w, "alpha", g[0], ".json") == !which);
        w.sd.staleRemove = nullptr;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(pruneApp(e, "alpha", 2, removed, &plans) == Status::Ok && removed == 2);
        CHECK(plans.size() == 1 && plans[0].items.size() == 2 && plans[0].items[which].gen == g[0]);
        CHECK(plans.size() == 1 && plans[0].items.size() == 2 && plans[0].items[which].unfinished == !!which);
        CHECK(!onCard(w, "alpha", g[0], ".bin") && !onCard(w, "alpha", g[1], ".bin"));
        CHECK(savedState(w, "alpha", g[2]) && verifiedCopyIs(w, "alpha", g[3], w.latest["alpha"]));
    }
}

// What changes while the list is on screen: a copy that is no longer what was shown is left; a
// pulled card or an operation begun meanwhile removes nothing.
static void test_prune_leaves_what_changed_while_the_list_was_shown() {
    World base;
    adopt(base, "alpha");
    std::vector<uint32_t> g = saves(base, "alpha", 2, 7);
    const uint32_t loose = g[5] + 3;
    base.sd.files[genFile("alpha", loose, ".bin")] = pattern(5, kDataSize);
    base.sd.settle();
    {
        World w = base;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        auto rewrite = [&](uint32_t gen, const std::string &from, const std::string &to) {
            std::vector<uint8_t> &side = w.sd.files[genFile("alpha", gen, ".json")];
            std::string text(side.begin(), side.end());
            text.replace(text.find(from), from.size(), to);
            side.assign(text.begin(), text.end());
        };
        a.meanwhile = [&] {
            // g[0]'s sidecar now names other content, g[1]'s another partition size, g[2] lost its
            // sidecar, and the loose copy got one.
            rewrite(
                g[0], hex(sha(w.sd.files[genFile("alpha", g[0], ".bin")])), hex(sha(pattern(77, kDataSize)))
            );
            rewrite(g[1], "\"size\":16384", "\"size\":8192");
            w.sd.files.erase(genFile("alpha", g[2], ".json"));
            w.sd.files[genFile("alpha", loose, ".json")] = w.sd.files[genFile("alpha", g[3], ".json")];
        };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::PruneIncomplete);
        CHECK(plans.size() == 1 && plans[0].items.size() == 5);
        if (plans.size() == 1 && plans[0].items.size() == 5) {
            CHECK(plans[0].items[0].result == PruneResult::Changed);
            CHECK(plans[0].items[1].result == PruneResult::Changed);
            CHECK(plans[0].items[2].result == PruneResult::Changed);
            CHECK(plans[0].items[3].result == PruneResult::Removed);
            CHECK(plans[0].items[4].gen == loose && plans[0].items[4].result == PruneResult::Changed);
        }
        CHECK(onCard(w, "alpha", g[0], ".bin") && onCard(w, "alpha", g[0], ".json"));
        CHECK(onCard(w, "alpha", g[1], ".json") && onCard(w, "alpha", g[2], ".bin"));
        CHECK(onCard(w, "alpha", loose, ".bin") && !onCard(w, "alpha", g[3], ".bin"));
        CHECK(verifiedCopyIs(w, "alpha", g[5], w.latest["alpha"]));
    }
    {
        World w = base;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { // removed elsewhere
            w.sd.files.erase(genFile("alpha", g[1], ".json"));
            w.sd.files.erase(genFile("alpha", g[1], ".bin"));
        };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::Ok);
    }
    {
        World w = base;
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { w.sd.inserted = false; };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::NoSd);
        for (const PrunePlan &p : plans)
            for (const PruneItem &i : p.items) CHECK(i.result == PruneResult::NotTried);
        w.sd.inserted = true;
        CHECK(w.sd.files == before);
    }
    {
        World w = base;
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { e.beginSwitch({"bravo", Choice::Fresh, 0}); };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::OpPending);
        for (const auto &kv : before)
            if (kv.first.compare(0, 16, "/lc/state/alpha/") == 0) CHECK(w.sd.files.count(kv.first) == 1);
    }
}

// Unfinished copies are listed by number whatever the card's order; one that can't be read is
// never offered (its size is unknown) and stays on the card.
static void test_prune_lists_unfinished_copies_in_order_and_skips_unreadable_ones() {
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    const uint32_t a = g + 3, b = g + 5, c = g + 7;
    w.sd.files[genFile("alpha", a, ".bin")] = pattern(6, 100);
    w.sd.files[genFile("alpha", b, ".bin")] = pattern(7, 200);
    w.sd.files[genFile("alpha", c, ".bin")] = pattern(8, 300);
    w.sd.failRead = [&](const std::string &p) { return p == genFile("alpha", b, ".bin"); };
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    Asked q;
    std::vector<PrunePlan> plans;
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 1, ask, &q, plans) == Status::Declined);
    CHECK(q.shown.size() == 1 && q.shown[0].items.size() == 2);
    if (q.shown.size() == 1 && q.shown[0].items.size() == 2) {
        CHECK(q.shown[0].items[0].gen == a && q.shown[0].items[0].size == 100);
        CHECK(q.shown[0].items[1].gen == c && q.shown[0].items[1].size == 300);
    }
    q.answer = true;
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 1, ask, &q, plans) == Status::Ok);
    CHECK(!onCard(w, "alpha", a, ".bin") && onCard(w, "alpha", b, ".bin") && !onCard(w, "alpha", c, ".bin"));
}

// The record is read again after the answer: a record that now marks a listed copy as the latest
// keeps that copy; a record that is no longer usable stops the prune before anything goes.
static void test_prune_rechecks_the_record_after_the_answer() {
    World base;
    adopt(base, "alpha");
    std::vector<uint32_t> g = saves(base, "alpha", 2, 5);
    base.sd.settle();
    {
        World w = base;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { // another writer marks g[0] as alpha's latest copy
            Record r = recordOf(w);
            for (LatestMark &m : r.marks)
                if (m.app.equals("alpha"))
                    m.gen = GenRef{g[0], sha(w.sd.files[genFile("alpha", g[0], ".bin")])};
            Digest fp;
            std::memcpy(fp.b, w.flash.mem.data() + kRec + 12, 32);
            RecordStore st(w.flash, w.hasher, kRec, 8, fp);
            Record cur;
            CHECK(st.load(cur) == RecordLoad::Ok && st.store(r));
            e.load();
        };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::PruneIncomplete);
        CHECK(plans.size() == 1 && plans[0].items.size() == 2);
        if (plans.size() == 1 && plans[0].items.size() == 2) {
            CHECK(plans[0].items[0].gen == g[0] && plans[0].items[0].result == PruneResult::Changed);
            CHECK(plans[0].items[1].result == PruneResult::Removed);
        }
        CHECK(savedState(w, "alpha", g[0]));
    }
    {
        World w = base;
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { // the record region is erased meanwhile
            std::fill(w.flash.mem.begin() + kRec, w.flash.mem.begin() + kRec + kRecSize, 0xFF);
            e.load();
        };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::RecordBlank);
        CHECK(w.sd.files == before);
    }
}

// A card pulled while the list is shown, while a confirmed copy's sidecar is read again, or as the
// card reports its removal done; and the same with the device's sticky mount (no card detect: the
// card stays "present" and every access fails). No copy is reported removed, nothing after it is
// tried, and a retry with the card back finishes.
static void test_a_card_pulled_mid_prune_is_never_reported_as_removed() {
    const char *when[] = {
        "while the list is shown", "while the sidecar is read again", "as its removal is reported"
    };
    for (int sticky = 0; sticky < 2; ++sticky)
        for (int at = 0; at < 3; ++at) {
            World w;
            adopt(w, "alpha");
            std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
            w.sd.stickyMount = sticky;
            const auto before = w.sd.files;
            const std::string side = genFile("alpha", g[0], ".json");
            bool armed = false;
            auto pull = [&](const std::string &p) {
                if (!armed || p != side) return false;
                w.sd.inserted = false;
                return true;
            };
            if (at == 1) w.sd.failRead = pull;
            if (at == 2) w.sd.staleRemove = pull;
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
            e.load();
            Asked a;
            a.answer = true;
            a.meanwhile = [&] {
                armed = true;
                if (at == 0) w.sd.inserted = false;
            };
            std::vector<PrunePlan> plans;
            const Status s = PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans);
            bool ok = s == (sticky ? Status::PruneIncomplete : Status::NoSd) && plans.size() == 1 &&
                      plans[0].items.size() == 2;
            if (ok) {
                ok = plans[0].items[0].result == (at == 2 ? PruneResult::Unknown : PruneResult::NotTried) &&
                     plans[0].items[1].result == PruneResult::NotTried;
            }
            armed = false;
            w.sd.inserted = true;
            ok = ok && w.sd.files == before;
            size_t removed = 0;
            ok = ok && pruneApp(e, "alpha", 2, removed) == Status::Ok && removed == 2 &&
                 !onCard(w, "alpha", g[0], ".json") && !onCard(w, "alpha", g[1], ".bin") &&
                 verifiedCopyIs(w, "alpha", g[3], w.latest["alpha"]);
            if (!ok) {
                CHECK(!"a pulled card was misreported");
                std::fprintf(stderr, "    sticky=%d %s: %s\n", sticky, when[at], statusText(s));
            }
        }
}

// What the card shows comes only from complete listings: exists() answering "absent" for files
// that are there changes nothing, a refused removal followed by a failed listing is reported as
// unknown (never removed), and a sidecar that can't be read again stops the prune.
static void test_prune_trusts_only_complete_listings() {
    {
        World w;
        adopt(w, "alpha");
        std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
        w.sd.blindExists = [&](const std::string &p) { return p.find("/lc/state/") == 0; };
        size_t removed = 0;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(pruneApp(e, "alpha", 2, removed) == Status::Ok && removed == 2);
        CHECK(!onCard(w, "alpha", g[0], ".json") && !onCard(w, "alpha", g[0], ".bin"));
        CHECK(!onCard(w, "alpha", g[1], ".json") && !onCard(w, "alpha", g[1], ".bin"));
        CHECK(savedState(w, "alpha", g[2]) && verifiedCopyIs(w, "alpha", g[3], w.latest["alpha"]));
    }
    for (int fault = 0; fault < 3; ++fault) {
        World w;
        adopt(w, "alpha");
        std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
        const std::string side = genFile("alpha", g[0], ".json");
        bool armed = false, refused = false;
        if (fault == 0) { // the sidecar removal is refused, then the card can't be listed
            w.sd.failRemove = [&](const std::string &p) { return p == side && (refused = true); };
            w.sd.failList = [&](const std::string &) { return refused; };
        } else if (fault == 1) { // the sidecar can't be read again (the card stays)
            w.sd.failRead = [&](const std::string &p) { return armed && p == side; };
        } else { // the copy's removal is reported failed although it went (a stale cache could show this)
            w.sd.silentRemove = [&](const std::string &p) { return p == genFile("alpha", g[0], ".bin"); };
        }
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { armed = true; };
        std::vector<PrunePlan> plans;
        CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::PruneIncomplete);
        CHECK(plans.size() == 1 && plans[0].items.size() == 2);
        if (plans.size() == 1 && plans[0].items.size() == 2) {
            CHECK(plans[0].items[0].result == (fault == 1 ? PruneResult::NotTried : PruneResult::Unknown));
            CHECK(plans[0].items[1].result == PruneResult::NotTried);
        }
        if (fault < 2) CHECK(w.sd.files == before);
        else CHECK(!onCard(w, "alpha", g[0], ".bin") && savedState(w, "alpha", g[1]));
    }
}

// The latest kept state's file is never offered, even with its sidecar lost: it holds the owner's
// newest saved bytes.
static void test_prune_never_offers_the_latest_copy_without_its_sidecar() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> g = saves(w, "alpha", 2, 4);
    w.sd.files.erase(genFile("alpha", g[2], ".json"));
    w.sd.settle();
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    Asked a;
    a.answer = true;
    std::vector<PrunePlan> plans;
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 1, ask, &a, plans) == Status::Ok);
    for (const PrunePlan &p : a.shown)
        for (const PruneItem &i : p.items) CHECK(i.gen != g[2]);
    CHECK(onCard(w, "alpha", g[2], ".bin") && !onCard(w, "alpha", g[0], ".bin"));
}

// An error while planning returns no list (nobody was asked about any copy); a card pulled after
// every copy went still reports them removed.
static void test_prune_reports_only_what_the_owner_was_asked_about() {
    {
        World w;
        adopt(w, "alpha");
        saves(w, "alpha", 2, 5);
        w.sd.dirs.insert("/lc/state/bravo");
        int bravo = 0;
        w.sd.failList = [&](const std::string &d) { return d == "/lc/state/bravo" && ++bravo == 2; };
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        std::vector<PrunePlan> plans;
        CHECK(
            PruneMechanicsTest::run(e, appIds({"alpha", "bravo"}), 2, ask, &a, plans) == Status::CaptureFailed
        );
        CHECK(plans.empty() && a.calls == 0);
    }
    {
        World w;
        adopt(w, "alpha");
        std::vector<uint32_t> g = saves(w, "alpha", 2, 4);
        bool armed = false;
        int n = 0;
        w.sd.failList = [&](const std::string &) { // the card goes after the last listing
            if (armed && ++n == 5) w.sd.inserted = false;
            return false;
        };
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { armed = true; };
        std::vector<PrunePlan> plans;
        CHECK(
            PruneMechanicsTest::run(e, appIds({"alpha"}), 2, ask, &a, plans) == Status::Ok && !w.sd.inserted
        );
        CHECK(
            plans.size() == 1 && plans[0].items.size() == 1 &&
            plans[0].items[0].result == PruneResult::Removed
        );
        w.sd.inserted = true;
        CHECK(!onCard(w, "alpha", g[0], ".json") && !onCard(w, "alpha", g[0], ".bin"));
    }
}

// FAT matches names ignoring case, and so does every reading of the card's numbers: a file a PC
// renamed to upper case still holds its number (the next one goes above it), and a sidecar in
// upper case next to its copy is a pair, never offered as an unfinished copy that removal then
// finds "changed" on every prune.
static void test_numbers_on_the_card_are_read_ignoring_case() {
    {
        World w;
        adopt(w, "alpha");
        saveNow(w);
        w.sd.files["/lc/state/alpha/0000002A.BIN"] = pattern(5, 100);
        Library lib(w.sd, w.hasher);
        uint32_t top = 0;
        CHECK(lib.highestNumber("alpha", top) && top == 0x2A);
    }
    World w;
    adopt(w, "alpha");
    const uint32_t g = saveNow(w);
    const uint32_t n = g + 4;
    w.sd.files[genFile("alpha", n, ".bin")] = pattern(3, 300);
    std::string up = genFile("alpha", n, ".json");
    for (size_t k = up.rfind('/') + 1; k < up.size(); ++k) up[k] = char(std::toupper((unsigned char)up[k]));
    w.sd.files[up] = {'{', '}'};
    w.sd.settle();
    const auto before = w.sd.files;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    Asked a;
    a.answer = true;
    std::vector<PrunePlan> plans;
    CHECK(PruneMechanicsTest::run(e, appIds({"alpha"}), 1, ask, &a, plans) == Status::Ok);
    for (const PrunePlan &p : a.shown)
        for (const PruneItem &i : p.items) CHECK(i.gen != n);
    CHECK(w.sd.files == before);
}

// "File left" means the sidecar's removal was reported done and a listing shows it gone. A sidecar
// removal the card reports failed, although a listing no longer shows the sidecar (a stale
// directory cache after a failed sync could show this), is "unknown"; a retry offers the copy as an
// unfinished one and finishes.
static void test_a_sidecar_removal_reported_failed_is_unknown_not_file_left() {
    World w;
    adopt(w, "alpha");
    std::vector<uint32_t> g = saves(w, "alpha", 2, 5);
    const std::string side = genFile("alpha", g[0], ".json");
    w.sd.silentRemove = [&](const std::string &p) { return p == side; };
    std::vector<PrunePlan> plans;
    size_t removed = 0;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        CHECK(pruneApp(e, "alpha", 2, removed, &plans) == Status::PruneIncomplete && removed == 0);
    }
    CHECK(plans.size() == 1 && plans[0].items.size() == 2);
    if (plans.size() == 1 && plans[0].items.size() == 2) {
        CHECK(plans[0].items[0].result == PruneResult::Unknown);
        CHECK(plans[0].items[1].result == PruneResult::NotTried);
    }
    CHECK(!onCard(w, "alpha", g[0], ".json") && onCard(w, "alpha", g[0], ".bin"));
    w.sd.silentRemove = nullptr;
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    CHECK(pruneApp(e, "alpha", 2, removed, &plans) == Status::Ok && removed == 2);
    CHECK(!onCard(w, "alpha", g[0], ".bin") && !onCard(w, "alpha", g[1], ".bin"));
    CHECK(savedState(w, "alpha", g[2]) && verifiedCopyIs(w, "alpha", g[3], w.latest["alpha"]));
}

#define LC_PRUNE_TESTS                                                                                       \
    T(test_prune_removes_nothing_unless_the_owner_confirms_the_list),                                        \
        T(test_prune_screens_confirm_only_on_the_remove_line),                                               \
        T(test_prune_stops_at_a_failed_removal_and_a_retry_finishes),                                        \
        T(test_a_removal_the_card_does_not_carry_out_is_never_reported),                                     \
        T(test_prune_leaves_what_changed_while_the_list_was_shown),                                          \
        T(test_prune_lists_unfinished_copies_in_order_and_skips_unreadable_ones),                            \
        T(test_prune_rechecks_the_record_after_the_answer),                                                  \
        T(test_a_card_pulled_mid_prune_is_never_reported_as_removed),                                        \
        T(test_prune_trusts_only_complete_listings),                                                         \
        T(test_prune_never_offers_the_latest_copy_without_its_sidecar),                                      \
        T(test_prune_reports_only_what_the_owner_was_asked_about),                                           \
        T(test_numbers_on_the_card_are_read_ignoring_case),                                                  \
        T(test_a_sidecar_removal_reported_failed_is_unknown_not_file_left),
