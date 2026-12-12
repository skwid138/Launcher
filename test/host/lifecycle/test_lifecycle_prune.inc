// Prune: the owner's confirmation and what a partly failed prune reports (included by
// test_lifecycle.cpp). The fault searches over prune are in test_lifecycle_faults.inc.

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
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
    e.load();
    Asked a;
    std::vector<PrunePlan> plans;
    Status s = Status::Ok;
    CHECK(!cutDuring(0, [&] { s = e.prune(appIds({"alpha", "bravo"}), 2, ask, &a, plans); }));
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
    CHECK(e.prune(appIds({"alpha", "bravo"}), 2, ask, &a, plans) == Status::Ok && a.calls == 2);
    CHECK(!onCard(w, "alpha", g[0], ".bin") && !onCard(w, "alpha", g[0], ".json"));
    CHECK(!onCard(w, "alpha", g[1], ".bin") && !onCard(w, "alpha", loose, ".bin"));
    CHECK(savedState(w, "alpha", g[2]) && savedState(w, "alpha", g[3]));
    for (const PrunePlan &p : plans)
        for (const PruneItem &i : p.items) CHECK(i.result == PruneResult::Removed);

    CHECK(e.prune(appIds({"alpha"}), 2, ask, &a, plans) == Status::Ok && plans.empty() && a.calls == 2);
    CHECK(e.prune(appIds({"alpha"}), 2, nullptr, nullptr, plans) == Status::BadRequest);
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
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        CHECK(e.prune(appIds({"alpha", "bravo"}), 1, ask, &ask1, plans) == Status::PruneIncomplete);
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
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
    e.load();
    CHECK(e.prune(appIds({"alpha", "bravo"}), 1, ask, &ask2, plans) == Status::Ok);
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
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
            e.load();
            CHECK(pruneApp(e, "alpha", 2, removed, &plans) == Status::PruneIncomplete && removed == 0);
        }
        CHECK(plans.size() == 1 && plans[0].items.size() == 2);
        if (plans.size() != 1 || plans[0].items.size() != 2) continue;
        CHECK(plans[0].items[0].result == (which ? PruneResult::FileLeft : PruneResult::Failed));
        CHECK(plans[0].items[1].result == PruneResult::NotTried && savedState(w, "alpha", g[1]));
        CHECK(onCard(w, "alpha", g[0], ".bin") && onCard(w, "alpha", g[0], ".json") == !which);
        w.sd.staleRemove = nullptr;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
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
    std::vector<uint32_t> g = saves(base, "alpha", 2, 6);
    const uint32_t loose = g[4] + 3;
    base.sd.files[genFile("alpha", loose, ".bin")] = pattern(5, kDataSize);
    base.sd.settle();
    {
        World w = base;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] {
            // g[0]'s sidecar now names other content; the loose copy got a sidecar.
            std::vector<uint8_t> &side = w.sd.files[genFile("alpha", g[0], ".json")];
            std::string text(side.begin(), side.end());
            const std::string old = hex(sha(w.sd.files[genFile("alpha", g[0], ".bin")]));
            text.replace(text.find(old), old.size(), hex(sha(pattern(77, kDataSize))));
            side.assign(text.begin(), text.end());
            w.sd.files[genFile("alpha", loose, ".json")] = w.sd.files[genFile("alpha", g[1], ".json")];
        };
        std::vector<PrunePlan> plans;
        CHECK(e.prune(appIds({"alpha"}), 2, ask, &a, plans) == Status::PruneIncomplete);
        CHECK(plans.size() == 1 && plans[0].items.size() == 4);
        if (plans.size() == 1 && plans[0].items.size() == 4) {
            CHECK(plans[0].items[0].result == PruneResult::Changed);
            CHECK(plans[0].items[1].result == PruneResult::Removed);
            CHECK(plans[0].items[2].result == PruneResult::Removed);
            CHECK(plans[0].items[3].gen == loose && plans[0].items[3].result == PruneResult::Changed);
        }
        CHECK(onCard(w, "alpha", g[0], ".bin") && onCard(w, "alpha", g[0], ".json"));
        CHECK(onCard(w, "alpha", loose, ".bin") && !onCard(w, "alpha", g[1], ".bin"));
        CHECK(verifiedCopyIs(w, "alpha", g[4], w.latest["alpha"]));
    }
    {
        World w = base;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { // removed elsewhere
            w.sd.files.erase(genFile("alpha", g[1], ".json"));
            w.sd.files.erase(genFile("alpha", g[1], ".bin"));
        };
        std::vector<PrunePlan> plans;
        CHECK(e.prune(appIds({"alpha"}), 2, ask, &a, plans) == Status::Ok);
    }
    {
        World w = base;
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { w.sd.inserted = false; };
        std::vector<PrunePlan> plans;
        CHECK(e.prune(appIds({"alpha"}), 2, ask, &a, plans) == Status::NoSd);
        for (const PrunePlan &p : plans)
            for (const PruneItem &i : p.items) CHECK(i.result == PruneResult::NotTried);
        w.sd.inserted = true;
        CHECK(w.sd.files == before);
    }
    {
        World w = base;
        const auto before = w.sd.files;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        Asked a;
        a.answer = true;
        a.meanwhile = [&] { e.beginSwitch({"bravo", Choice::Fresh, 0}); };
        std::vector<PrunePlan> plans;
        CHECK(e.prune(appIds({"alpha"}), 2, ask, &a, plans) == Status::OpPending);
        for (const auto &kv : before)
            if (kv.first.compare(0, 16, "/lc/state/alpha/") == 0) CHECK(w.sd.files.count(kv.first) == 1);
    }
}

#define LC_PRUNE_TESTS                                                                                       \
    T(test_prune_removes_nothing_unless_the_owner_confirms_the_list),                                        \
        T(test_prune_screens_confirm_only_on_the_remove_line),                                               \
        T(test_prune_stops_at_a_failed_removal_and_a_retry_finishes),                                        \
        T(test_a_removal_the_card_does_not_carry_out_is_never_reported),                                     \
        T(test_prune_leaves_what_changed_while_the_list_was_shown),
