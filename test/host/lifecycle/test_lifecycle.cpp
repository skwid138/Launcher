// Host tests for src/lifecycle (compiled unmodified from the tree under test). See README.md.
// Production-code tests: everything here runs the real lifecycle sources against fakes. The
// lab's Python fault model (skwid138/cardputer-lab, research/guest-environments/lifecycle) is a
// separate, model-only artefact; the tests named after its counterexamples re-establish each property against
// this code.
#include "deadline.h"
#include "fakes.h"
#include "lc_choices.h"
#include "lc_engine.h"
#include "lc_guard.h"
#include "lc_layout.h"
#include "lc_record.h"
#include "lc_store.h"
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>

using namespace lc;

long g_budget = -1;
static int g_failures = 0;
static const char *g_test = "";

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            ++g_failures;                                                                                    \
            std::fprintf(stderr, "  FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_test, #cond);               \
        }                                                                                                    \
    } while (0)
#define CHECK_EQ(a, b)                                                                                       \
    do {                                                                                                     \
        auto va = (a);                                                                                       \
        auto vb = (b);                                                                                       \
        if (!(va == vb)) {                                                                                   \
            ++g_failures;                                                                                    \
            std::fprintf(                                                                                    \
                stderr,                                                                                      \
                "  FAIL %s:%d [%s] %s == %s (%d vs %d)\n",                                                   \
                __FILE__,                                                                                    \
                __LINE__,                                                                                    \
                g_test,                                                                                      \
                #a,                                                                                          \
                #b,                                                                                          \
                int(va),                                                                                     \
                int(vb)                                                                                      \
            );                                                                                               \
        }                                                                                                    \
    } while (0)

// ---------------------------------------------------------------- the test world

// A scaled-down C/S2 layout: the engine is layout-generic, and small slots keep exhaustive
// power-cut searches fast. kPolicy is checked against the real Cardputer policy's shape below.
static const Region kMini[] = {
    {"nvs",     0x01, 0x02, 0x9000,  0x5000,  Role::System     },
    {"otadata", 0x01, 0x00, 0xE000,  0x2000,  Role::System     },
    {"app0",    0x00, 0x20, 0x10000, 0x10000, Role::Launcher   },
    {"meshco",  0x00, 0x10, 0x20000, 0x10000, Role::Resident   },
    {"mcdata",  0x01, 0x82, 0x30000, 0x8000,  Role::Resident   },
    {"bitpir",  0x00, 0x11, 0x40000, 0x20000, Role::ManagedApp },
    {"spiffs",  0x01, 0x82, 0x60000, 0x4000,  Role::ManagedData},
    {"lcrec",   0x40, 0x00, 0x68000, 0x8000,  Role::Record     },
};
static const Policy kPolicy = {kMini, sizeof kMini / sizeof kMini[0], 0x80000, 8};
constexpr uint32_t kApp = 0x40000, kAppSize = 0x20000, kData = 0x60000, kDataSize = 0x4000, kRec = 0x68000,
                   kRecSize = 0x8000;

static std::vector<uint8_t> pattern(uint32_t seed, size_t n) {
    std::vector<uint8_t> v(n);
    uint32_t x = seed * 2654435761u + 12345;
    for (auto &b : v) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b = uint8_t(x);
    }
    return v;
}

static Digest sha(const std::vector<uint8_t> &v) {
    Sha256 h;
    Digest d;
    h.begin();
    h.update(v.data(), v.size());
    h.finish(d);
    return d;
}

static std::string hex(const Digest &d) {
    char out[65];
    digestToHex(d, out);
    return out;
}

static std::vector<uint8_t> blank(size_t n = kDataSize) { return std::vector<uint8_t>(n, 0xFF); }

struct Package {
    std::string app;
    std::vector<uint8_t> image;
    std::string format;
};

// The esp_image_header_t fields the header check reads: magic, segment count, chip id (ESP32-S3
// is 9), revision range (any).
static void plausibleHeader(std::vector<uint8_t> &img) {
    img[0] = 0xE9;
    img[1] = 3;
    img[12] = 9;
    img[13] = 0;
    img[15] = 0;
    img[16] = 0;
    img[17] = 0xFF;
    img[18] = 0xFF;
}

static std::string
manifestJson(const Package &p, const std::string &extra = "", const std::string &adm = "") {
    char buf[1024];
    std::snprintf(
        buf,
        sizeof buf,
        "{\"schema\":1,\"app_id\":\"%s\",\"name\":\"%s\",\"version\":\"1.0\","
        "\"image\":{\"file\":\"%s.bin\",\"size\":%zu,\"sha256\":\"%s\"},"
        "\"data\":{\"label\":\"spiffs\",\"subtype\":130,\"size\":%u,\"fs\":\"littlefs\",\"format\":\"%s\"},"
        "\"admission\":{%s}%s}",
        p.app.c_str(),
        p.app.c_str(),
        p.app.c_str(),
        p.image.size(),
        hex(sha(p.image)).c_str(),
        kDataSize,
        p.format.c_str(),
        adm.empty() ? "\"fs_only\":true,\"nvs_state\":false,\"raw_flash\":false,\"self_update\":false"
                    : adm.c_str(),
        extra.c_str()
    );
    return buf;
}

// The bootloader's own check, for synthetic images: the magic, and the slot holding a known
// package byte for byte (a stand-in for the header, checksum and appended SHA-256 checks).
struct FakeCheck : ImageCheck {
    const FakeFlash *flash = nullptr;
    const std::map<std::string, Package> *pkgs = nullptr;
    bool fail = false;
    bool bootable(uint32_t offset, uint32_t size) override;
    bool headerOk(const uint8_t *h, size_t len) override {
        return len >= 24 && h[12] == 9 && h[13] == 0 && h[1] >= 1 && h[1] <= 16;
    }
};

struct World {
    FakeFlash flash{0x80000};
    FakeSd sd;
    Sha256 hasher;
    FakeCheck check;
    ManagedLayout layout;
    uint32_t session = 1;
    bool powerOn = true; // this boot began from power-on (a power cycle passes the barrier)
    std::map<std::string, Package> pkgs;
    std::map<std::string, std::vector<uint8_t>> latest; // ground truth: each app's newest kept data
    std::vector<uint8_t> initial;                       // flash before any lifecycle operation

    // The image check points into this world's flash and packages: rebind it on every copy.
    World(const World &o)
        : flash(o.flash), sd(o.sd), hasher(o.hasher), check(o.check), layout(o.layout), session(o.session),
          powerOn(o.powerOn), pkgs(o.pkgs), latest(o.latest), initial(o.initial) {
        check.flash = &flash;
        check.pkgs = &pkgs;
    }
    World &operator=(const World &o) {
        flash = o.flash;
        sd = o.sd;
        hasher = o.hasher;
        check = o.check;
        layout = o.layout;
        session = o.session;
        powerOn = o.powerOn;
        pkgs = o.pkgs;
        latest = o.latest;
        initial = o.initial;
        check.flash = &flash;
        check.pkgs = &pkgs;
        return *this;
    }
    World() {
        TableEntry t[sizeof kMini / sizeof kMini[0]];
        for (size_t i = 0; i < kPolicy.count; ++i) {
            const Region &r = kMini[i];
            t[i] = TableEntry{r.type, r.subtype, r.offset, r.size, {0}, 0};
            std::memcpy(t[i].label, r.label, 17);
        }
        if (resolveLayout(kPolicy, t, kPolicy.count, layout) != LayoutState::Managed) throw "bad test layout";
        check.flash = &flash;
        check.pkgs = &pkgs;
        // Something recognisable everywhere the engine must never write.
        auto fill = pattern(99, flash.mem.size());
        std::copy(fill.begin(), fill.end(), flash.mem.begin());
        std::fill(flash.mem.begin() + kApp, flash.mem.begin() + kApp + kAppSize, 0xFF);
        std::fill(flash.mem.begin() + kRec, flash.mem.begin() + kRec + kRecSize, 0xFF);
        addPackage("alpha", 0x2123, "alpha-lfs-1");
        addPackage("bravo", 0x3007, "bravo-lfs-1");
        // alpha is installed (enabled) with its first data version, as stock Launcher left it.
        installRaw("alpha");
        latest["alpha"] = pattern(1001, kDataSize);
        setData(latest["alpha"]);
        sd.settle();
        initial = flash.mem;
    }
    void addPackage(const std::string &app, size_t size, const std::string &format) {
        Package p{app, pattern(uint32_t(std::hash<std::string>()(app)), size), format};
        plausibleHeader(p.image);
        pkgs[app] = p;
        putPackage(p, manifestJson(p));
    }
    void putPackage(const Package &p, const std::string &manifest) {
        std::string dir = "/lc/pkg/" + p.app;
        sd.dirs.insert("/lc");
        sd.dirs.insert("/lc/pkg");
        sd.dirs.insert(dir);
        sd.files[dir + "/manifest.json"] = std::vector<uint8_t>(manifest.begin(), manifest.end());
        sd.files[dir + "/" + p.app + ".bin"] = p.image;
    }
    void installRaw(const std::string &app) {
        const auto &img = pkgs[app].image;
        std::fill(flash.mem.begin() + kApp, flash.mem.begin() + kApp + kAppSize, 0xFF);
        std::copy(img.begin(), img.end(), flash.mem.begin() + kApp);
    }
    void setData(const std::vector<uint8_t> &d) { std::copy(d.begin(), d.end(), flash.mem.begin() + kData); }
    std::vector<uint8_t> data() const {
        return std::vector<uint8_t>(flash.mem.begin() + kData, flash.mem.begin() + kData + kDataSize);
    }
    uint8_t head() const { return flash.mem[kApp]; }
    // A power cycle (the owner's barrier: off with USB unplugged, then on), or with `powerCycle`
    // false a reboot without one (a software reset, a deep-sleep wake, a watchdog), which leaves
    // the card powered: its writes are no more durable than before, and the barrier stays shut.
    void reboot(bool revert = false, bool powerCycle = true) {
        if (powerCycle) sd.cut(revert);
        ++session;
        powerOn = powerCycle;
    }
    // The app whose package the slot holds (with its first byte read as 0xE9), or "".
    std::string slotApp() const {
        for (auto &kv : pkgs) {
            std::vector<uint8_t> img(
                flash.mem.begin() + kApp, flash.mem.begin() + kApp + kv.second.image.size()
            );
            img[0] = 0xE9;
            if (img == kv.second.image) return kv.first;
        }
        return "";
    }
    // A guest runs and changes its data (only when Launcher would let it boot).
    void run(const std::string &app, uint32_t version) {
        Engine e(flash, sd, hasher, check, layout, session, powerOn);
        e.load();
        if (!e.launchAllowed() || slotApp() != app) throw "run: app not launchable";
        latest[app] = pattern(uint32_t(std::hash<std::string>()(app)) + version, kDataSize);
        setData(latest[app]);
    }
    bool sdHasCopy(const std::string &app, const std::vector<uint8_t> &content) const {
        std::string prefix = "/lc/state/" + app + "/";
        std::string want = hex(sha(content));
        for (auto &kv : sd.files) {
            const std::string &p = kv.first;
            if (p.compare(0, prefix.size(), prefix) || p.size() < 4 || p.substr(p.size() - 4) != ".bin")
                continue;
            if (kv.second != content) continue;
            auto side = sd.files.find(p.substr(0, p.size() - 4) + ".json");
            if (side == sd.files.end()) continue;
            std::string s(side->second.begin(), side->second.end());
            if (s.find("\"sha256\":\"" + want + "\"") != std::string::npos) return true;
        }
        return false;
    }
};

bool FakeCheck::bootable(uint32_t offset, uint32_t size) {
    if (fail || flash->mem[offset] != 0xE9) return false;
    for (auto &kv : *pkgs) {
        const auto &img = kv.second.image;
        if (img.size() <= size && std::equal(img.begin(), img.end(), flash->mem.begin() + offset))
            return true;
    }
    return false;
}

// Runs `fn`; returns true if the power was cut during it.
template <typename F> static bool cutDuring(long budget, F fn) {
    g_budget = budget;
    try {
        fn();
    } catch (PowerLoss &) {
        g_budget = -1;
        return true;
    }
    g_budget = -1;
    return false;
}

// Begins with `start`, then reboots and resumes through every barrier until it settles.
template <typename F> static Status drive(World &w, F start) {
    Status s;
    {
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        s = start(e);
    }
    for (int i = 0; i < 8 && s == Status::NeedsReboot; ++i) {
        w.reboot();
        Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
        e.load();
        s = e.resume();
    }
    return s;
}

static Status adopt(World &w, const char *app) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.adopt(app);
}

static Status switchTo(World &w, const char *app, Choice c, uint32_t gen = 0) {
    return drive(w, [&](Engine &e) { return e.beginSwitch({app, c, gen}); });
}

static Record recordOf(World &w) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.record();
}

static bool launchable(World &w) {
    Engine e(w.flash, w.sd, w.hasher, w.check, w.layout, w.session, w.powerOn);
    e.load();
    return e.launchAllowed();
}

// Bytes outside the managed slots and the record are exactly as they were.
static bool othersUntouched(const World &w) {
    for (size_t a = 0; a < w.flash.mem.size(); ++a) {
        bool mine = (a >= kApp && a < kApp + kAppSize) || (a >= kData && a < kData + kDataSize) ||
                    (a >= kRec && a < kRec + kRecSize);
        if (!mine && w.flash.mem[a] != w.initial[a]) return false;
    }
    return true;
}

// ---------------------------------------------------------------- unit: hashing, layout, record

static void test_sha256_vectors() {
    CHECK(hex(sha({})) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    std::vector<uint8_t> abc = {'a', 'b', 'c'};
    CHECK(hex(sha(abc)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string s = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(
        hex(sha(std::vector<uint8_t>(s.begin(), s.end()))) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
    );
}

static void test_cardputer_policy_matches_the_post_stage8_table() {
    const Policy &p = cardputerAdvPolicy();
    CHECK(policyValid(p));
    TableEntry t[16];
    for (size_t i = 0; i < p.count; ++i) {
        t[i] = TableEntry{
            p.regions[i].type, p.regions[i].subtype, p.regions[i].offset, p.regions[i].size, {0}, 0
        };
        std::memcpy(t[i].label, p.regions[i].label, 17);
    }
    ManagedLayout l;
    CHECK(resolveLayout(p, t, p.count, l) == LayoutState::Managed);
    CHECK_EQ(l.app.offset, 0x350000u);
    CHECK_EQ(l.app.size, 0x3E0000u);
    CHECK_EQ(l.data.offset, 0x730000u);
    CHECK_EQ(l.data.size, 0x70000u);
    CHECK_EQ(l.record.offset, 0x7F0000u);
    CHECK_EQ(l.record.size, 0x10000u);
    CHECK_EQ(l.recordSectors, 8u);
    // The post-Stage-8 table without a record partition is unmanaged: the fork acts as stock.
    CHECK(resolveLayout(p, t, p.count - 1, l) == LayoutState::Unmanaged);
    // The record entry present but anything else different: fail closed.
    TableEntry moved[16];
    std::memcpy(moved, t, sizeof moved);
    moved[7].offset = 0x740000; // spiffs moved
    CHECK(resolveLayout(p, moved, p.count, l) == LayoutState::Mismatch);
    std::memcpy(moved, t, sizeof moved);
    moved[8].offset = 0x3C0000; // stock compaction moved the record down after a delete
    CHECK(resolveLayout(p, moved, p.count, l) == LayoutState::Mismatch);
    std::memcpy(moved, t, sizeof moved);
    std::strcpy(moved[8].label, "other"); // the record relabelled, its type intact
    CHECK(resolveLayout(p, moved, p.count, l) == LayoutState::Mismatch);
    std::memcpy(moved, t, sizeof moved);
    moved[8].type = 0x01; // the record's type changed, its label intact
    CHECK(resolveLayout(p, moved, p.count, l) == LayoutState::Mismatch);
    // An extra entry (a legacy install into the free tail) is a mismatch too.
    std::memcpy(moved, t, sizeof moved);
    moved[p.count] = TableEntry{0x00, 0x12, 0x7B0000, 0x10000, "extra", 0};
    CHECK(resolveLayout(p, moved, p.count + 1, l) == LayoutState::Mismatch);
}

static void test_malformed_policies_are_rejected() {
    Region r[sizeof kMini / sizeof kMini[0]];
    std::memcpy(r, kMini, sizeof r);
    Policy p = {r, kPolicy.count, kPolicy.flashSize, 8};
    CHECK(policyValid(p));
    r[6].offset = 0x5F000; // overlaps the managed app slot
    CHECK(!policyValid(p));
    std::memcpy(r, kMini, sizeof r);
    p.recordSectors = 1; // a ring needs two sectors
    CHECK(!policyValid(p));
    p.recordSectors = 9; // more ring sectors than the record region holds
    CHECK(!policyValid(p));
    p.recordSectors = 8;
    std::memcpy(r, kMini, sizeof r);
    r[4].role = Role::ManagedData; // two managed data slots
    CHECK(!policyValid(p));
    std::memcpy(r, kMini, sizeof r);
    r[2].offset = 0x10800; // not sector aligned
    CHECK(!policyValid(p));
}

static const Digest kFp = {
    {1, 2, 3}
};

static Record sampleRecord() {
    Record r;
    clearRecord(r);
    r.nextGen = 7;
    r.slot.state = SlotState::Installed;
    r.slot.app.set("alpha");
    r.slot.image = sha(pattern(1, 10));
    r.slot.imageSize = 1234;
    r.data.state = DataState::Owned;
    r.data.owner.set("alpha");
    r.data.format.set("alpha-lfs-1");
    return r;
}

static void test_record_round_trip_and_ab_alternation() {
    World w;
    RecordStore st(w.flash, w.hasher, kRec, 2, kFp);
    Record r;
    CHECK(st.load(r) == RecordLoad::Blank);
    Record a = sampleRecord();
    CHECK(st.store(a));
    CHECK_EQ(a.seq, 1u);
    Record b = a;
    b.op.phase = Phase::Leaving;
    b.op.target.set("bravo");
    CHECK(st.store(b));
    CHECK_EQ(b.seq, 2u);
    Record got;
    RecordStore st2(w.flash, w.hasher, kRec, 2, kFp);
    CHECK(st2.load(got) == RecordLoad::Ok);
    CHECK_EQ(got.seq, 2u);
    CHECK(got.op.target.equals("bravo"));
    CHECK(got.slot.app.equals("alpha"));
    CHECK_EQ(got.nextGen, 7u);
    // One erase per write, alternating between the two sectors.
    CHECK_EQ(w.flash.sectorErases[kRec], 1);
    CHECK_EQ(w.flash.sectorErases[kRec + 0x1000], 1);
}

static void test_record_write_cut_at_every_step_keeps_old_or_new() {
    for (TearMode mode : {TearMode::Prefix, TearMode::Bits}) {
        for (long k = 0;; ++k) {
            World w;
            w.flash.tear = mode;
            RecordStore st(w.flash, w.hasher, kRec, 2, kFp);
            Record r;
            st.load(r);
            Record a = sampleRecord();
            st.store(a);
            Record b = a;
            b.op.phase = Phase::Writing;
            bool cut = cutDuring(k, [&] { st.store(b); });
            RecordStore again(w.flash, w.hasher, kRec, 2, kFp);
            Record got;
            CHECK(again.load(got) == RecordLoad::Ok);
            CHECK(got.seq == 1 || got.seq == 2);
            CHECK(got.seq == 2 ? got.op.phase == Phase::Writing : got.op.phase == Phase::None);
            if (!cut) {
                CHECK_EQ(got.seq, 2u);
                break;
            }
            // After a cut the next write still works and wins.
            Record c = got;
            c.op.phase = Phase::Enabling;
            CHECK(again.store(c));
            RecordStore third(w.flash, w.hasher, kRec, 2, kFp);
            CHECK(third.load(got) == RecordLoad::Ok && got.op.phase == Phase::Enabling);
        }
    }
}

static void test_record_corrupt_and_ambiguous_regions_refuse_writes() {
    World w;
    RecordStore st(w.flash, w.hasher, kRec, 2, kFp);
    Record r;
    st.load(r);
    Record a = sampleRecord();
    st.store(a);
    st.store(a);
    // Damage both copies: corrupt, and nothing may be written over it.
    w.flash.mem[kRec + 40] ^= 0x01;
    w.flash.mem[kRec + 0x1000 + 40] ^= 0x01;
    RecordStore st2(w.flash, w.hasher, kRec, 2, kFp);
    CHECK(st2.load(r) == RecordLoad::Corrupt);
    CHECK(!st2.store(a));
    // Only the very first copy, cut while written: still blank (no operation can be lost).
    World f;
    RecordStore sf(f.flash, f.hasher, kRec, 2, kFp);
    sf.load(r);
    Record first = sampleRecord();
    sf.store(first);
    f.flash.mem[kRec + 40] ^= 0x01;
    RecordStore sf2(f.flash, f.hasher, kRec, 2, kFp);
    CHECK(sf2.load(r) == RecordLoad::Blank);
    // ...but the same damage in another ring sector is not a first write: corrupt.
    World g;
    std::copy(
        f.flash.mem.begin() + kRec, f.flash.mem.begin() + kRec + 0x1000, g.flash.mem.begin() + kRec + 0x1000
    );
    std::fill(g.flash.mem.begin() + kRec, g.flash.mem.begin() + kRec + 0x1000, 0xFF);
    RecordStore sg(g.flash, g.hasher, kRec, 2, kFp);
    CHECK(sg.load(r) == RecordLoad::Corrupt);
    // Two valid copies with the same sequence but different contents: ambiguous.
    World v;
    RecordStore s3(v.flash, v.hasher, kRec, 2, kFp);
    s3.load(r);
    Record x = sampleRecord();
    s3.store(x);
    std::vector<uint8_t> copyA(v.flash.mem.begin() + kRec, v.flash.mem.begin() + kRec + 0x1000);
    Record y = sampleRecord();
    y.data.owner.set("bravo");
    s3.store(y); // seq 2 in sector B
    // Forge sector B into a different valid seq-1 record: rewrite it via a second store sequence.
    World u;
    RecordStore s4(u.flash, u.hasher, kRec, 2, kFp);
    s4.load(r);
    Record z = sampleRecord();
    z.data.owner.set("bravo");
    s4.store(z); // seq 1 in sector A of u
    std::copy(
        u.flash.mem.begin() + kRec, u.flash.mem.begin() + kRec + 0x1000, v.flash.mem.begin() + kRec + 0x1000
    );
    std::copy(copyA.begin(), copyA.end(), v.flash.mem.begin() + kRec);
    RecordStore s5(v.flash, v.hasher, kRec, 2, kFp);
    CHECK(s5.load(r) == RecordLoad::Ambiguous);
    CHECK(!s5.store(x));
    // A read error is not "blank".
    v.flash.failReads = true;
    CHECK(s5.load(r) == RecordLoad::ReadError);
}

static void test_record_rejects_noncanonical_and_out_of_range_fields() {
    World w;
    RecordStore st(w.flash, w.hasher, kRec, 2, kFp);
    Record r;
    st.load(r);
    Record ok = sampleRecord();
    st.store(ok);
    Record a = sampleRecord();
    a.slot.state = SlotState(3);
    st.store(a); // seq 2: an out-of-range state with a valid hash
    RecordStore st2(w.flash, w.hasher, kRec, 2, kFp);
    CHECK(st2.load(r) == RecordLoad::Ok && r.seq == 1); // never decoded: the older copy stands
    Record b = sampleRecord();
    b.op.phase = Phase(9);
    st2.store(b);
    st2.store(b); // both copies now carry an out-of-range phase
    RecordStore st3(w.flash, w.hasher, kRec, 2, kFp);
    CHECK(st3.load(r) == RecordLoad::Corrupt);
}

// ---------------------------------------------------------------- unit: manifests

static void test_manifest_parses_and_admits() {
    World w;
    Manifest m;
    std::string j = manifestJson(w.pkgs["alpha"]);
    CHECK(parseManifest(j.c_str(), j.size(), "alpha", m) == Status::Ok);
    CHECK(m.app.equals("alpha"));
    CHECK(m.imageSize == 0x2123);
    CHECK(m.imageSha == sha(w.pkgs["alpha"].image));
    CHECK(admitted(m));
    CHECK(dataShapeMatches(m, w.layout.data));
}

static void test_manifest_refusals() {
    World w;
    const Package &p = w.pkgs["alpha"];
    Manifest m;
    auto bad = [&](const std::string &j, const char *app = "alpha") {
        return parseManifest(j.c_str(), j.size(), app, m) == Status::ManifestInvalid;
    };
    CHECK(bad(manifestJson(p), "bravo"));                // id differs from its directory
    CHECK(bad(manifestJson(p, ",\"extra\":1")));         // unknown key
    CHECK(bad(manifestJson(p, "", "\"fs_only\":true"))); // admission incomplete
    CHECK(bad("{\"schema\":2}"));                        // wrong schema
    CHECK(bad("not json"));
    std::string j = manifestJson(p);
    std::string upper = j;
    upper.replace(upper.find("\"sha256\":\"") + 10, 1, "G"); // not hex
    CHECK(bad(upper));
    std::string badId = j;
    badId.replace(badId.find("\"app_id\":\"alpha\""), 16, "\"app_id\":\"Alpha\"");
    CHECK(bad(badId, "Alpha"));
    std::string trav = j;
    trav.replace(trav.find("alpha.bin"), 9, "../a.bin");
    CHECK(bad(trav));
    // Admission flags parse but exclude the guest.
    std::string raw =
        manifestJson(p, "", "\"fs_only\":true,\"nvs_state\":false,\"raw_flash\":true,\"self_update\":false");
    CHECK(parseManifest(raw.c_str(), raw.size(), "alpha", m) == Status::Ok && !admitted(m));
    std::string nvs =
        manifestJson(p, "", "\"fs_only\":true,\"nvs_state\":true,\"raw_flash\":false,\"self_update\":false");
    CHECK(parseManifest(nvs.c_str(), nvs.size(), "alpha", m) == Status::Ok && !admitted(m));
    std::string upd =
        manifestJson(p, "", "\"fs_only\":true,\"nvs_state\":false,\"raw_flash\":false,\"self_update\":true");
    CHECK(parseManifest(upd.c_str(), upd.size(), "alpha", m) == Status::Ok && !admitted(m));
    std::string fs = manifestJson(
        p, "", "\"fs_only\":false,\"nvs_state\":false,\"raw_flash\":false,\"self_update\":false"
    );
    CHECK(parseManifest(fs.c_str(), fs.size(), "alpha", m) == Status::Ok && !admitted(m));
}

static void test_app_ids_follow_the_lab_manifest_rule() {
    CHECK(validAppId("bit-pirate"));
    CHECK(validAppId("meshtastic_2.7"));
    CHECK(validAppId("a"));
    CHECK(!validAppId(""));
    CHECK(!validAppId("-x"));
    CHECK(!validAppId("x."));
    CHECK(!validAppId("X"));
    CHECK(!validAppId("a/b"));
    CHECK(!validAppId("a b"));
    CHECK(validAppId(std::string(48, 'a').c_str()));
    CHECK(!validAppId(std::string(49, 'a').c_str()));
}

// Each part uses helpers from the ones before it: keep this order.
// clang-format off
#include "test_lifecycle_manifest.inc"
#include "test_lifecycle_flows.inc"
#include "test_lifecycle_faults.inc"
#include "test_lifecycle_guard.inc"
#include "test_lifecycle_gate.inc"
// clang-format on

// Persisted formats (see test_the_persisted_formats_are_pinned).
static const std::string kCardputerFingerprint =
    "8b467cf8dd9ced1ade37ef251c4eccdd02c1dae1848cc93689727994fb2e23fa";
static const std::string kRecordCopyDigest =
    "f8e1081d3fe209a52d7f857b8b5b992f2fad94feb0601faa25f455fd30a9a3aa";
#include "test_lifecycle_prune.inc"
#include "test_lifecycle_review.inc"
#include "test_lifecycle_generations.inc"

int main() {
    if (!armDeadline()) return 2;
    struct {
        const char *name;
        void (*fn)();
    } tests[] = {
#define T(name) {#name, name}
        T(test_sha256_vectors),
        T(test_cardputer_policy_matches_the_post_stage8_table),
        T(test_malformed_policies_are_rejected),
        T(test_record_round_trip_and_ab_alternation),
        T(test_record_write_cut_at_every_step_keeps_old_or_new),
        T(test_record_corrupt_and_ambiguous_regions_refuse_writes),
        T(test_record_rejects_noncanonical_and_out_of_range_fields),
        T(test_manifest_parses_and_admits),
        T(test_manifest_refusals),
        T(test_app_ids_follow_the_lab_manifest_rule),
        LC_MANIFEST_TESTS
        LC_FLOW_TESTS LC_FAULT_TESTS LC_GUARD_TESTS LC_GATE_TESTS LC_REVIEW_TESTS LC_PRUNE_TESTS
            LC_GENERATION_TESTS
#undef T
    };
    int failed = 0;
    const char *only = std::getenv("LC_ONLY"); // run only the tests whose name contains this
    for (auto &t : tests) {
        if (only && !std::strstr(t.name, only)) continue;
        g_test = t.name;
        int before = g_failures;
        auto start = std::chrono::steady_clock::now();
        t.fn();
        auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                .count();
        bool ok = g_failures == before;
        if (!ok) ++failed;
        std::printf("%s %s (%lld ms)\n", ok ? "PASS" : "FAIL", t.name, (long long)ms);
    }
    std::printf("%d of %zu tests failed\n", failed, sizeof tests / sizeof tests[0]);
    return failed ? 1 : 0;
}
