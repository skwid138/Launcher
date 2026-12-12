// Power-cut searches over the owner's milestone (included by test_lifecycle.cpp).
//
// Every step of the scenario is run with a cut before each flash erase/program and each SD
// mutation, with and without SD-REVERT of the session's writes, then recovered by resume() or,
// where allowed, abort(). After every cut, before any recovery, INV1 and INV2 must hold; after
// recovery the step must complete as the owner asked. A seeded subset injects up to three cuts
// per step across the whole scenario.

struct Step {
    const char *name;
    std::function<Status(World &)> run;
    std::string target;                                    // "" for a save
    std::function<std::vector<uint8_t>(World &)> expected; // the target's data afterwards
    std::function<void(World &)> after;                    // the guest runs (no faults)
};

static uint32_t oldestGen(World &w, const char *app) {
    Library lib(w.sd, w.hasher);
    std::vector<uint32_t> gens;
    lib.listGenerations(app, gens);
    for (uint32_t g : gens) {
        Generation info;
        if (lib.verifyGeneration(app, g, w.layout.data, info) == Status::Ok) return g;
    }
    return 0;
}

static std::vector<uint8_t> genContent(World &w, const char *app, uint32_t gen) {
    return w.sd.files[genFile(app, gen, ".bin")];
}

static std::vector<Step> scenario() {
    std::vector<Step> s;
    s.push_back(
        {"install bravo fresh",
         [](World &w) { return switchTo(w, "bravo", Choice::Fresh); },
         "bravo",
         [](World &) { return blank(); },
         [](World &w) { w.run("bravo", 1); }}
    );
    s.push_back(
        {"restore alpha",
         [](World &w) { return switchTo(w, "alpha", Choice::Restore); },
         "alpha",
         [](World &w) { return w.latest["alpha"]; },
         [](World &w) { w.run("alpha", 2); }}
    );
    s.push_back(
        {"restore bravo",
         [](World &w) { return switchTo(w, "bravo", Choice::Restore); },
         "bravo",
         [](World &w) { return w.latest["bravo"]; },
         [](World &w) { w.run("bravo", 3); }}
    );
    s.push_back(
        {"save bravo",
         [](World &w) {
             Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
             e.load();
             uint32_t gen = 0;
             return e.save(gen);
         },
         "",
         [](World &w) { return w.data(); },
         [](World &w) { w.run("bravo", 4); }}
    );
    s.push_back(
        {"roll bravo back to its oldest copy",
         [](World &w) { return switchTo(w, "bravo", Choice::Restore, oldestGen(w, "bravo")); },
         "bravo",
         [](World &w) { return genContent(w, "bravo", oldestGen(w, "bravo")); },
         [](World &w) { w.run("bravo", 5); }}
    );
    s.push_back(
        {"reinstall bravo keeping its data",
         [](World &w) { return switchTo(w, "bravo", Choice::Keep); },
         "bravo",
         [](World &w) { return w.latest["bravo"]; },
         [](World &) {}}
    );
    s.push_back(
        {"restore alpha again",
         [](World &w) { return switchTo(w, "alpha", Choice::Restore); },
         "alpha",
         [](World &w) { return w.latest["alpha"]; },
         [](World &) {}}
    );
    return s;
}

// Whether the step's outcome holds now.
static bool reached(World &w, const Step &st, const std::vector<uint8_t> &want) {
    if (recordOf(w).pending()) return false;
    if (st.target.empty()) return w.sdHasCopy(w.slotApp(), want);
    return w.slotApp() == st.target && w.head() == 0xE9 && w.data() == want && launchable(w);
}

// A copy the engine itself would accept (sidecar and file verify) whose content is `content`.
static bool
verifiedCopyIs(World &w, const std::string &app, uint32_t gen, const std::vector<uint8_t> &content) {
    Library lib(w.sd, w.hasher);
    Generation g;
    if (lib.verifyGeneration(app.c_str(), gen, w.layout.data, g) != Status::Ok) return false;
    auto it = w.sd.files.find(genFile(app.c_str(), gen, ".bin"));
    return it != w.sd.files.end() && it->second == content;
}

// INV1 with the owner's choice for this step allowed for its target, and INV2 for every version
// that was newest when the step began: live in flash, or in a verified copy that the record's
// latest mark for that app names (so "restore latest" finds exactly it).
static bool stepInvariants(
    World &w, const Step &st, const std::vector<uint8_t> &want,
    const std::map<std::string, std::vector<uint8_t>> &keep, std::string &why
) {
    if (!othersUntouched(w)) return why = "write outside the managed slots", false;
    if (w.head() == 0xE9) {
        std::string app = w.slotApp();
        if (app.empty()) return why = "an enabled image matches no package", false;
        bool own = keep.count(app) && w.data() == keep.at(app);
        bool chosen = app == st.target && w.data() == want;
        if (!own && !chosen) return why = "bootable " + app + " is not on its own data", false;
    }
    Record r = recordOf(w);
    for (auto &kv : keep) {
        if (w.data() == kv.second) continue;
        const GenRef *mark = nullptr;
        for (const LatestMark &m : r.marks)
            if (m.app.equals(kv.first.c_str())) mark = &m.gen;
        if (!mark || !verifiedCopyIs(w, kv.first, mark->gen, kv.second))
            return why = "the newest data of " + kv.first + " is not live nor its latest copy", false;
    }
    return true;
}

static World worldBefore(size_t stepIndex) {
    World w;
    adopt(w, "alpha");
    auto steps = scenario();
    for (size_t i = 0; i < stepIndex; ++i) {
        std::vector<uint8_t> want = steps[i].expected(w);
        Status s = steps[i].run(w);
        if (s != Status::Ok) throw "scenario step failed without faults";
        if (!steps[i].target.empty()) w.latest[steps[i].target] = want;
        steps[i].after(w);
        w.reboot();
    }
    return w;
}

// Recovers after a cut: resume (through barriers) or, when `tryAbort` and allowed, abort. A
// resumed operation must reach the outcome by itself; the step is run again only when the cut
// came before it was recorded, or after the owner aborted. Returns false if anything refuses.
static bool recoverAndFinish(
    World &w, const Step &st, const std::vector<uint8_t> &want, bool tryAbort, std::string &why
) {
    Record r = recordOf(w);
    bool resumed = false;
    if (r.pending()) {
        bool canAbort = r.op.phase == Phase::Leaving || r.op.phase == Phase::Captured;
        if (tryAbort && canAbort) {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
            e.load();
            std::string outgoing = e.record().op.outgoing.s;
            if (e.abort() != Status::Ok) return why = "abort refused", false;
            if (!outgoing.empty() &&
                (w.slotApp() != outgoing || w.head() != 0xE9 || w.data() != w.latest[outgoing]))
                return why = "abort did not restore the outgoing guest on its data", false;
        } else {
            Status s = drive(w, [](Engine &e) { return e.resume(); });
            if (s != Status::Ok) return why = std::string("resume: ") + statusText(s), false;
            resumed = true;
        }
    }
    if (resumed && !st.target.empty() && !reached(w, st, want))
        return why = "resume did not finish the switch", false;
    if (!reached(w, st, want)) {
        Status s = st.run(w);
        if (s != Status::Ok) return why = std::string("re-run: ") + statusText(s), false;
    }
    if (!reached(w, st, want)) return why = "outcome not reached", false;
    return true;
}

static void test_every_single_cut_in_the_milestone_keeps_data_and_recovers() {
    auto steps = scenario();
    long total = 0;
    for (size_t i = 0; i < steps.size(); ++i) {
        const World base = worldBefore(i);
        for (long k = 0;; ++k) {
            bool anyCut = false;
            for (int variant = 0; variant < 4; ++variant) {
                const bool revert = variant & 1, tryAbort = variant & 2;
                World w = base;
                std::vector<uint8_t> want = steps[i].expected(w);
                auto keep = w.latest;
                w.sd.settle();
                bool cut = cutDuring(k, [&] { steps[i].run(w); });
                if (!cut) {
                    std::string why;
                    if (!reached(w, steps[i], want)) {
                        CHECK(!"step without a cut did not complete");
                        std::fprintf(stderr, "    step '%s'\n", steps[i].name);
                    }
                    break;
                }
                anyCut = true;
                ++total;
                w.reboot(revert);
                std::string why;
                bool ok = stepInvariants(w, steps[i], want, keep, why) &&
                          recoverAndFinish(w, steps[i], want, tryAbort, why) &&
                          stepInvariants(w, steps[i], want, keep, why);
                if (!ok) {
                    CHECK(!"invariant or recovery failed");
                    std::fprintf(
                        stderr,
                        "    step '%s' cut %ld revert=%d abort=%d: %s\n",
                        steps[i].name,
                        k,
                        revert,
                        tryAbort,
                        why.c_str()
                    );
                    return;
                }
            }
            if (!anyCut) break;
        }
    }
    std::printf("    %ld single-cut schedules over %zu steps\n", total, steps.size());
}

static void test_torn_bits_at_every_single_cut_keep_data() {
    // Same search with partially programmed bytes instead of clean prefixes, resume only.
    auto steps = scenario();
    long total = 0;
    for (size_t i = 0; i < steps.size(); ++i) {
        const World base = worldBefore(i);
        for (long k = 0;; ++k) {
            World w = base;
            w.flash.tear = TearMode::Bits;
            std::vector<uint8_t> want = steps[i].expected(w);
            auto keep = w.latest;
            if (!cutDuring(k, [&] { steps[i].run(w); })) break;
            ++total;
            w.reboot();
            std::string why;
            if (!(stepInvariants(w, steps[i], want, keep, why) &&
                  recoverAndFinish(w, steps[i], want, false, why))) {
                CHECK(!"torn-bits invariant or recovery failed");
                std::fprintf(stderr, "    step '%s' cut %ld: %s\n", steps[i].name, k, why.c_str());
                return;
            }
        }
    }
    std::printf("    %ld torn-bits schedules\n", total);
}

// LC_SEED and LC_RUNS override the seed and the number of runs (deeper searches by hand).
static long envLong(const char *name, long fallback) {
    const char *v = std::getenv(name);
    return v && *v ? std::strtol(v, nullptr, 10) : fallback;
}

static void test_seeded_multi_cut_runs_keep_data_and_finish() {
    const int runs = int(envLong("LC_RUNS", 300));
    const unsigned seed = unsigned(envLong("LC_SEED", 20261211));
    std::mt19937 rng(seed);
    auto steps = scenario();
    long cuts = 0;
    for (int run = 0; run < runs; ++run) {
        World w;
        adopt(w, "alpha");
        for (auto &st : steps) {
            std::vector<uint8_t> want = st.expected(w);
            auto keep = w.latest;
            int faults = 0;
            for (int attempt = 0; attempt < 12; ++attempt) {
                w.sd.settle();
                long budget = faults < 3 && rng() % 3 ? long(rng() % 60) : -1;
                bool cut = false;
                Status s = Status::Ok;
                if (recordOf(w).pending()) {
                    // A cut during recovery itself: the pending operation is resumed or aborted.
                    std::string why;
                    bool done = true;
                    cut =
                        cutDuring(budget, [&] { done = recoverAndFinish(w, st, want, rng() % 4 == 0, why); });
                    if (!cut && !done) {
                        CHECK(!"recovery refused without a cut");
                        std::fprintf(stderr, "    run %d step '%s': %s\n", run, st.name, why.c_str());
                        return;
                    }
                } else if (!reached(w, st, want)) {
                    cut = cutDuring(budget, [&] { s = st.run(w); });
                }
                if (!cut) {
                    if (reached(w, st, want)) break;
                    continue;
                }
                ++faults;
                ++cuts;
                w.reboot(rng() % 2);
                std::string why;
                if (!stepInvariants(w, st, want, keep, why)) {
                    CHECK(!"multi-cut invariant failed");
                    std::fprintf(
                        stderr, "    run %d step '%s' fault %d: %s\n", run, st.name, faults, why.c_str()
                    );
                    return;
                }
            }
            if (!reached(w, st, want)) {
                std::string why;
                if (!recoverAndFinish(w, st, want, false, why)) {
                    CHECK(!"multi-cut run did not finish");
                    std::fprintf(stderr, "    run %d step '%s': %s\n", run, st.name, why.c_str());
                    return;
                }
            }
            if (!st.target.empty()) w.latest[st.target] = want;
            st.after(w);
            w.reboot();
        }
    }
    std::printf("    %d seeded runs (seed %u), %ld cuts\n", runs, seed, cuts);
}

// Every single cut during abort, from every Leaving/Captured state the scenario's single cuts
// reach; then the owner aborts again (or nothing is pending): the outgoing app is back on its
// own data, and nothing that was newest is lost on the way.
static void test_every_cut_during_abort_keeps_data_and_finishes() {
    auto steps = scenario();
    long cuts = 0, starts = 0;
    for (size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].target.empty()) continue;
        const World base = worldBefore(i);
        for (long k = 0;; ++k) {
            World w0 = base;
            std::vector<uint8_t> want = steps[i].expected(w0);
            auto keep = w0.latest;
            w0.sd.settle();
            if (!cutDuring(k, [&] { steps[i].run(w0); })) break;
            w0.reboot();
            Record r = recordOf(w0);
            if (!r.pending() || (r.op.phase != Phase::Leaving && r.op.phase != Phase::Captured)) continue;
            ++starts;
            const std::string outgoing = r.op.outgoing.s;
            for (long j = 0;; ++j) {
                World w = w0;
                bool cut = cutDuring(j, [&] {
                    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
                    e.load();
                    e.abort();
                });
                if (!cut) break;
                ++cuts;
                w.reboot(j % 2);
                std::string why;
                if (!stepInvariants(w, steps[i], want, keep, why)) {
                    CHECK(!"invariant after a cut during abort");
                    std::fprintf(stderr, "    step '%s' k=%ld j=%ld: %s\n", steps[i].name, k, j, why.c_str());
                    return;
                }
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
                e.load();
                Status s = e.record().pending() ? e.abort() : Status::Ok;
                bool back = outgoing.empty() || (w.slotApp() == outgoing && w.head() == 0xE9 &&
                                                 w.data() == keep.at(outgoing) && launchable(w));
                if (s != Status::Ok || !back) {
                    CHECK(!"abort did not finish after a cut");
                    std::fprintf(
                        stderr, "    step '%s' k=%ld j=%ld: %s\n", steps[i].name, k, j, statusText(s)
                    );
                    return;
                }
            }
        }
    }
    std::printf("    %ld cuts during abort from %ld pending states\n", cuts, starts);
    CHECK(cuts > 0);
}

// A switch stopped in Writing with its pinned copy gone (the owner must choose).
static World worldNeedingRecovery(uint32_t &b1, std::vector<uint8_t> &v1) {
    World w;
    adopt(w, "alpha");
    switchTo(w, "bravo", Choice::Fresh);
    w.latest["bravo"] = blank();
    w.run("bravo", 1);
    b1 = saveNow(w);
    v1 = w.latest["bravo"];
    w.run("bravo", 2);
    uint32_t b2 = saveNow(w);
    w.reboot();
    switchTo(w, "alpha", Choice::Restore);
    w.run("alpha", 7);
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        e.beginSwitch({"bravo", Choice::Restore, b2});
    }
    w.reboot();
    w.sd.files.erase(genFile("bravo", b2, ".bin"));
    w.sd.settle();
    resumeNow(w);
    return w;
}

// Every single cut during recover() (a fresh start, or another verified copy): whatever boots is
// on data someone chose, and the owner's choice is reached afterwards.
static void test_every_cut_during_recover_lands_on_the_owners_choice() {
    long cuts = 0;
    for (int fresh = 0; fresh < 2; ++fresh) {
        uint32_t b1 = 0;
        std::vector<uint8_t> v1;
        const World base = worldNeedingRecovery(b1, v1);
        CHECK(recordOf(const_cast<World &>(base)).op.phase == Phase::Writing);
        const std::vector<uint8_t> want = fresh ? blank() : v1;
        for (long j = 0;; ++j) {
            World w = base;
            bool cut = cutDuring(j, [&] {
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
                e.load();
                e.recover(fresh ? Choice::Fresh : Choice::Restore, fresh ? 0 : b1);
            });
            if (!cut) {
                CHECK(w.slotApp() == "bravo" && w.data() == want && launchable(w));
                break;
            }
            ++cuts;
            w.reboot(j % 2);
            if (w.head() == 0xE9) {
                bool ok = (w.slotApp() == "alpha" && w.data() == w.latest["alpha"]) ||
                          (w.slotApp() == "bravo" && w.data() == want);
                if (!ok) CHECK(!"enabled on data nobody chose after a cut in recover");
            }
            Status s = recordOf(w).pending() ? drive(w, [](Engine &e) { return e.resume(); }) : Status::Ok;
            if (s == Status::GenerationCorrupt) { // the cut came before recover's record write
                Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
                e.load();
                s = e.recover(fresh ? Choice::Fresh : Choice::Restore, fresh ? 0 : b1);
            }
            if (s != Status::Ok || w.slotApp() != "bravo" || w.data() != want || !launchable(w)) {
                CHECK(!"recover did not finish after a cut");
                std::fprintf(stderr, "    fresh=%d j=%ld: %s\n", fresh, j, statusText(s));
                return;
            }
        }
    }
    std::printf("    %ld cuts during recover\n", cuts);
    CHECK(cuts > 0);
}

// Every single cut during prune: the latest copy and every kept one survive, and a second prune
// finishes the job.
static void test_every_cut_during_prune_keeps_the_latest_copy() {
    World base;
    adopt(base, "alpha");
    std::vector<uint32_t> gens;
    for (uint32_t v = 2; v <= 5; ++v) {
        base.run("alpha", v);
        gens.push_back(saveNow(base));
    }
    base.sd.files[genFile("alpha", gens[3] + 9, ".bin")] = pattern(4, kDataSize); // a failed attempt
    base.sd.settle();
    long cuts = 0;
    for (long j = 0;; ++j) {
        World w = base;
        size_t removed = 0;
        bool cut = cutDuring(j, [&] {
            Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
            e.load();
            e.prune("alpha", 2, removed);
        });
        w.reboot(j % 2);
        CHECK(verifiedCopyIs(w, "alpha", gens[3], w.latest["alpha"]));
        CHECK(w.sd.files.count(genFile("alpha", gens[2], ".bin")) == 1);
        if (!cut) break;
        ++cuts;
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session);
        e.load();
        CHECK(e.prune("alpha", 2, removed) == Status::Ok);
        CHECK(
            !w.sd.files.count(genFile("alpha", gens[0], ".json")) &&
            !w.sd.files.count(genFile("alpha", gens[3] + 9, ".bin"))
        );
    }
    std::printf("    %ld cuts during prune\n", cuts);
    CHECK(cuts > 0);
}

#define LC_FAULT_TESTS                                                                                       \
    T(test_every_single_cut_in_the_milestone_keeps_data_and_recovers),                                       \
        T(test_torn_bits_at_every_single_cut_keep_data), T(test_seeded_multi_cut_runs_keep_data_and_finish), \
        T(test_every_cut_during_abort_keeps_data_and_finishes),                                              \
        T(test_every_cut_during_recover_lands_on_the_owners_choice),                                         \
        T(test_every_cut_during_prune_keeps_the_latest_copy),
