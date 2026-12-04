// Host regression tests for Launcher's src/backup_manager.cpp (compiled unmodified from
// the tree under test against the fakes in fakes/). See README.md.
#include "SD.h"
#include "backup_manager.h"
#include "display.h"
#include "esp_flash.h"
#include "partition_table_model.h"
#include <ArduinoJson.h>
#include <chrono>
#include <cstdarg>
#include <functional>

long g_stepBudget = -1;
long g_freeBytes = -1;
bool g_dropWrites = false;
long g_lostTail = 0;
long g_byteStepLimit = -1;
std::function<bool(const std::string &, const std::string &)> g_renameFails;
std::function<bool(const std::string &)> g_readOpenFails;
FakeCard g_card;
SDFS SD;
int prog_handler = 0;
std::vector<std::string> g_errors;
std::vector<std::string> g_messages;
static bool g_flashReadFails = false;

static std::vector<uint8_t> g_flash(0x100000, 0xFF);
static std::vector<esp_partition_t> g_parts;

void displayRedStripe(const String &) {}
void displayMsg(String t, bool) { g_messages.push_back(t.str()); }
void displayError(String t, bool) { g_errors.push_back(t.str()); }
void progressHandler(size_t, size_t) {}
void launcherConsolePrintf(const char *, ...) {}
bool setupSdCard() { return true; }
bool launcherPatchReducedLittlefsSuperblocks(uint32_t, uint32_t, String *, bool *) { return true; }
bool launcherPartitionReadCurrentUnchecked(LauncherPartitionTable &t, String *) {
    t.entries.clear();
    for (auto &p : g_parts) {
        LauncherPartitionEntry e;
        e.offset = p.address;
        e.size = p.size;
        std::strncpy(e.label, p.label, 16);
        t.entries.push_back(e);
    }
    return true;
}
const LauncherPartitionEntry *launcherPartitionFindByLabel(const LauncherPartitionTable &t, const char *l) {
    for (auto &e : t.entries)
        if (std::strcmp(e.label, l) == 0) return &e;
    return nullptr;
}
const esp_partition_t *
esp_partition_find_first(esp_partition_type_t, esp_partition_subtype_t, const char *l) {
    for (auto &p : g_parts)
        if (std::strcmp(p.label, l) == 0) return &p;
    return nullptr;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n) {
    std::fill(g_flash.begin() + p->address + off, g_flash.begin() + p->address + off + n, 0xFF);
    return ESP_OK;
}
esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t n) {
    std::memcpy(g_flash.data() + p->address + off, src, n);
    return ESP_OK;
}
esp_err_t esp_flash_read(void *, void *buf, uint32_t a, uint32_t n) {
    if (g_flashReadFails) return ESP_FAIL;
    std::memcpy(buf, g_flash.data() + a, n);
    return ESP_OK;
}
esp_err_t esp_flash_write(void *, const void *buf, uint32_t a, uint32_t n) {
    std::memcpy(g_flash.data() + a, buf, n);
    return ESP_OK;
}
esp_err_t esp_flash_erase_region(void *, uint32_t a, uint32_t n) {
    std::fill(g_flash.begin() + a, g_flash.begin() + a + n, 0xFF);
    return ESP_OK;
}

// ---------------------------------------------------------------------------------------
static int g_failures = 0;
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                           \
            g_failures++;                                                                                    \
            return;                                                                                          \
        }                                                                                                    \
    } while (0)

static const uint32_t kSize = 0x2000;
static void addPart(const char *label, uint32_t addr) {
    esp_partition_t p{};
    p.address = addr;
    p.size = kSize;
    std::strncpy(p.label, label, 16);
    g_parts.push_back(p);
}
static void putFile(const std::string &path, size_t n, uint8_t v) {
    g_card.files[path] = std::vector<uint8_t>(n, v);
}
static bool regionIs(uint32_t addr, uint8_t v) {
    for (uint32_t i = 0; i < kSize; i++)
        if (g_flash[addr + i] != v) return false;
    return true;
}

// Two partitions of app "aaaa0001"; p1 at 0x10000, p2 at 0x20000, both holding 0x55.
static void seedRestoreFixture(bool p1Backup, bool p2Backup, bool p2File, bool p2Part) {
    g_card = FakeCard{};
    g_card.dirs.insert("/bkp");
    g_card.dirs.insert("/bkp/aaaa0001-app");
    g_parts.clear();
    addPart("p1", 0x10000);
    if (p2Part) addPart("p2", 0x20000);
    std::fill(g_flash.begin(), g_flash.end(), 0x55);
    g_errors.clear();
    BackupInstallInfo info;
    info.appNum = "aaaa0001";
    info.sdFilepath = "/fw/app.bin";
    info.appName = "app";
    info.partitions.push_back({"SPIFFS", "p1", p1Backup ? "/bkp/aaaa0001-app/SPIFFS.p1.0.bin" : ""});
    info.partitions.push_back({"SPIFFS", "p2", p2Backup ? "/bkp/aaaa0001-app/SPIFFS.p2.0.bin" : ""});
    if (!saveInstalledToConfig(info)) std::abort();
    if (p1Backup) putFile("/bkp/aaaa0001-app/SPIFFS.p1.0.bin", kSize, 0x11);
    if (p2Backup && p2File) putFile("/bkp/aaaa0001-app/SPIFFS.p2.0.bin", kSize, 0x22);
}

static void test_restore_partition_missing_target_fails() {
    seedRestoreFixture(true, true, true, false);
    CHECK(!restorePartitionFromBackup("p2", "/bkp/aaaa0001-app/SPIFFS.p2.0.bin"));
}

static void test_restore_last_missing_file_fails_before_writing() {
    seedRestoreFixture(true, true, false, true);
    CHECK(!restoreLastBackupForApp("aaaa0001"));
    CHECK(regionIs(0x10000, 0x55)); // nothing erased or written
    CHECK(regionIs(0x20000, 0x55));
}

static void test_restore_last_missing_partition_fails_before_writing() {
    seedRestoreFixture(true, true, true, false);
    CHECK(!restoreLastBackupForApp("aaaa0001"));
    CHECK(regionIs(0x10000, 0x55));
}

static void test_restore_last_happy_path() {
    seedRestoreFixture(true, true, true, true);
    CHECK(restoreLastBackupForApp("aaaa0001"));
    CHECK(regionIs(0x10000, 0x11));
    CHECK(regionIs(0x20000, 0x22));
}

static void test_restore_last_skips_partition_never_backed_up() {
    seedRestoreFixture(true, false, false, true);
    CHECK(restoreLastBackupForApp("aaaa0001"));
    CHECK(regionIs(0x10000, 0x11));
    CHECK(regionIs(0x20000, 0x55));
}

// ---------------------------------------------------------------------------------------
// Backup index (/bkp/backupData.json) under power loss.
static const char *kOld1 = "/bkp/aaaa0001-app/SPIFFS.p1.0.bin";
static const char *kOld2 = "/bkp/aaaa0001-app/SPIFFS.p2.0.bin";
static const char *kNew1 = "/bkp/aaaa0001-app/SPIFFS.p1.1.bin";
static const char *kNew2 = "/bkp/aaaa0001-app/SPIFFS.p2.1.bin";

static FakeCard seedIndex() {
    g_card = FakeCard{};
    g_card.dirs.insert("/bkp");
    BackupInstallInfo a{
        "aaaa0001", "/fw/app.bin", "app", {{"SPIFFS", "p1", kOld1}, {"SPIFFS", "p2", kOld2}}
    };
    BackupInstallInfo b{
        "bbbb0002", "/fw/other.bin", "other", {{"FAT", "vfs", "/bkp/bbbb0002-other/FAT.vfs.0.bin"}}
    };
    if (!saveInstalledToConfig(a) || !saveInstalledToConfig(b)) std::abort();
    return g_card;
}

// Runs op with a step budget; returns true if it ran to completion.
static bool runWithBudget(long budget, const std::function<void()> &op) {
    g_stepBudget = budget;
    bool done = true;
    try {
        op();
    } catch (const PowerLoss &) { done = false; }
    g_stepBudget = -1;
    return done;
}

static long stepsFor(const std::function<void()> &op) {
    FakeCard saved = g_card;
    long budget = 0;
    while (!runWithBudget(budget, op)) {
        g_card = saved;
        budget++;
    }
    g_card = saved;
    return budget;
}

static String pathOf(const BackupInstallInfo &info, const char *label) {
    for (auto &p : info.partitions)
        if (p.label == label) return p.lastBackupPath;
    return "<absent>";
}

static void test_index_survives_power_loss_at_every_step() {
    FakeCard seed = seedIndex();
    auto update = []() { updateInstalledBackupPath("aaaa0001", "p1", kNew1); };
    long total = stepsFor(update);
    for (long k = 0; k <= total; k++) {
        g_card = seed;
        bool done = runWithBudget(k, update);
        BackupInstallInfo a = loadInstalledFromConfig("aaaa0001");
        BackupInstallInfo b = loadInstalledFromConfig("bbbb0002");
        if (a.appNum != "aaaa0001" || b.appNum != "bbbb0002") {
            std::fprintf(stderr, "  power loss after %ld of %ld steps lost the index\n", k, total);
        }
        CHECK(a.appNum == "aaaa0001");
        CHECK(b.appNum == "bbbb0002");
        String p1 = pathOf(a, "p1");
        CHECK(p1 == kOld1 || p1 == kNew1);
        CHECK(pathOf(a, "p2") == kOld2);
        if (done) CHECK(p1 == kNew1);
    }
}

using RenamePredicate = std::function<bool(const std::string &, const std::string &)>;

// Makes renames matching the predicate fail (an SD error, not a power cut) while in scope.
struct RenameFailure {
    explicit RenameFailure(RenamePredicate fails) { g_renameFails = std::move(fails); }
    ~RenameFailure() { g_renameFails = nullptr; }
};

static const std::string kIndex = "/bkp/backupData.json";
static const std::string kIndexNew = kIndex + ".new";
static const std::string kIndexOld = kIndex + ".old";
static const char *kJunk = "{\"Installed\":[{\"app";

static bool renamesToIndex(const std::string &, const std::string &to) { return to == kIndex; }

// Limits cut points inside each file write to the first two bytes while in scope. A strict
// prefix of a JSON document never parses, so later cut points only repeat the "partial"
// state and would make the nested searches below quadratic in the index size.
struct CoarseWrites {
    CoarseWrites() { g_byteStepLimit = 2; }
    ~CoarseWrites() { g_byteStepLimit = -1; }
};

// From `seed`: update p1, interrupted after k1 steps (renames matching fails1 failing), then
// update p2, interrupted after k2 steps (fails2), for every k1 and k2. The index must stay
// readable, and the second attempt must never lose what the index showed after the first.
static void checkTwoUpdatesAtEveryStep(
    const FakeCard &seed, RenamePredicate fails1 = nullptr, RenamePredicate fails2 = nullptr
) {
    CoarseWrites coarse;
    bool ok2 = false;
    auto update1 = []() { updateInstalledBackupPath("aaaa0001", "p1", kNew1); };
    auto update2 = [&ok2]() { ok2 = updateInstalledBackupPath("aaaa0001", "p2", kNew2); };
    g_card = seed;
    long total1;
    {
        RenameFailure f(fails1);
        total1 = stepsFor(update1);
    }
    for (long k1 = 0; k1 <= total1; k1++) {
        g_card = seed;
        {
            RenameFailure f(fails1);
            runWithBudget(k1, update1);
        }
        String seen1 = pathOf(loadInstalledFromConfig("aaaa0001"), "p1");
        FakeCard afterFirst = g_card;
        RenameFailure f(fails2);
        long total2 = stepsFor(update2);
        for (long k2 = 0; k2 <= total2; k2++) {
            g_card = afterFirst;
            ok2 = false;
            bool done = runWithBudget(k2, update2);
            BackupInstallInfo a = loadInstalledFromConfig("aaaa0001");
            if (a.appNum != "aaaa0001") std::fprintf(stderr, "  k1=%ld k2=%ld: index lost\n", k1, k2);
            CHECK(a.appNum == "aaaa0001");
            CHECK(loadInstalledFromConfig("bbbb0002").appNum == "bbbb0002");
            if (pathOf(a, "p1") != seen1) {
                std::fprintf(
                    stderr,
                    "  k1=%ld k2=%ld: p1 regressed from %s to %s\n",
                    k1,
                    k2,
                    seen1.c_str(),
                    pathOf(a, "p1").c_str()
                );
            }
            CHECK(pathOf(a, "p1") == seen1);
            String p2 = pathOf(a, "p2");
            CHECK(p2 == kOld2 || p2 == kNew2);
            if (done && ok2) CHECK(p2 == kNew2);
            if (done && !fails2) CHECK(ok2);
        }
    }
}

// A second interrupted update must never lose what recovery after the first one showed.
static void test_index_survives_two_power_losses() { checkTwoUpdatesAtEveryStep(seedIndex()); }

// The seeded index (apps aaaa0001 and bbbb0002) kept only at `validAt`, with `primary` (if
// given) as the contents of the index file itself, e.g. junk.
static FakeCard seedIndexOnlyAt(const std::string &validAt, const char *primary = nullptr) {
    seedIndex();
    std::vector<uint8_t> valid = g_card.files[kIndex];
    for (const std::string &p : {kIndex, kIndexNew, kIndexOld}) g_card.files.erase(p);
    g_card.files[validAt] = valid;
    if (primary) g_card.files[kIndex] = std::vector<uint8_t>(primary, primary + std::strlen(primary));
    return g_card;
}

// ".new" alone (a first write cut before its rename): recovery, then later updates.
static void test_only_new_copy_survives_later_updates() {
    checkTwoUpdatesAtEveryStep(seedIndexOnlyAt(kIndexNew));
}

// ".new" alone and it cannot be renamed into place: it must not be overwritten.
static void test_only_new_copy_kept_when_its_rename_fails() {
    FakeCard seed = seedIndexOnlyAt(kIndexNew);
    checkTwoUpdatesAtEveryStep(seed, renamesToIndex, renamesToIndex);
    g_card = seed;
    {
        RenameFailure f(renamesToIndex);
        CHECK(!updateInstalledBackupPath("aaaa0001", "p1", kNew1));
    }
    CHECK(g_card.files[kIndexNew] == seed.files.at(kIndexNew)); // untouched
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
    CHECK(updateInstalledBackupPath("aaaa0001", "p1", kNew1)); // works once renames do
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kNew1);
}

// An unreadable index whose valid copy is ".new" (outside the power-cut model, e.g. a bad
// sector): the copy must survive updates, with or without working renames.
static void test_corrupt_index_with_new_copy_survives_updates() {
    FakeCard seed = seedIndexOnlyAt(kIndexNew, kJunk);
    checkTwoUpdatesAtEveryStep(seed);
    checkTwoUpdatesAtEveryStep(seed, renamesToIndex, renamesToIndex);
    checkTwoUpdatesAtEveryStep(seed, renamesToIndex, nullptr);
}

// Same with the valid copy in ".old".
static void test_corrupt_index_with_old_copy_survives_updates() {
    FakeCard seed = seedIndexOnlyAt(kIndexOld, kJunk);
    checkTwoUpdatesAtEveryStep(seed);
    checkTwoUpdatesAtEveryStep(seed, renamesToIndex, renamesToIndex);
}

// The final rename fails (".new" stays the newest copy); later updates, failing or not,
// must not lose what the index then showed.
static void test_failed_final_rename_then_updates() {
    checkTwoUpdatesAtEveryStep(seedIndex(), renamesToIndex, renamesToIndex);
    checkTwoUpdatesAtEveryStep(seedIndex(), renamesToIndex, nullptr);
}

// Renaming the index to ".old" fails: the update fails and the index is unchanged.
static void test_failed_backup_rename_keeps_index() {
    FakeCard seed = seedIndex();
    auto toOld = [](const std::string &, const std::string &to) { return to == kIndexOld; };
    checkTwoUpdatesAtEveryStep(seed, toOld, toOld);
    g_card = seed;
    {
        RenameFailure f(toOld);
        CHECK(!updateInstalledBackupPath("aaaa0001", "p1", kNew1));
    }
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
}

// The card acknowledges the new copy but keeps nothing: the update must fail, not replace
// the index with an empty file and drop the previous copy.
static void test_lost_write_fails_and_keeps_index() {
    FakeCard seed = seedIndex();
    g_dropWrites = true;
    bool ok = updateInstalledBackupPath("aaaa0001", "p1", kNew1);
    g_dropWrites = false;
    CHECK(!ok);
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
    CHECK(updateInstalledBackupPath("aaaa0001", "p1", kNew1));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kNew1);
}

// A full card must fail the update and keep the previous index.
static void test_index_full_card_fails_and_keeps_index() {
    seedIndex();
    g_freeBytes = 40;
    bool ok = updateInstalledBackupPath("aaaa0001", "p1", kNew1);
    g_freeBytes = -1;
    CHECK(!ok);
    BackupInstallInfo a = loadInstalledFromConfig("aaaa0001");
    CHECK(a.appNum == "aaaa0001");
    CHECK(pathOf(a, "p1") == kOld1);
}

// The very first index write interrupted, then the next one too: the index must stay
// usable (a later complete write succeeds and is readable).
static void test_first_index_write_interrupted_twice() {
    BackupInstallInfo a{"aaaa0001", "/fw/app.bin", "app", {{"SPIFFS", "p1", kOld1}}};
    BackupInstallInfo b{"bbbb0002", "/fw/other.bin", "other", {{"FAT", "vfs", ""}}};
    BackupInstallInfo c{"cccc0003", "/fw/third.bin", "third", {{"SPIFFS", "spiffs", ""}}};
    g_card = FakeCard{};
    g_card.dirs.insert("/bkp");
    FakeCard empty = g_card;
    CoarseWrites coarse;
    auto save1 = [&]() { saveInstalledToConfig(a); };
    auto save2 = [&]() { saveInstalledToConfig(b); };
    long total1 = stepsFor(save1);
    for (long k1 = 0; k1 <= total1; k1++) {
        g_card = empty;
        runWithBudget(k1, save1);
        FakeCard afterFirst = g_card;
        long total2 = stepsFor(save2);
        for (long k2 = 0; k2 <= total2; k2++) {
            g_card = afterFirst;
            runWithBudget(k2, save2);
            bool saved = saveInstalledToConfig(c);
            if (!saved) std::fprintf(stderr, "  k1=%ld k2=%ld: index unusable afterwards\n", k1, k2);
            CHECK(saved);
            CHECK(loadInstalledFromConfig("cccc0003").appNum == "cccc0003");
        }
    }
}

// Damage to the index itself (outside the power-cut model, e.g. a bad sector or a FAT entry
// left at zero length): the previous copy kept as ".old" is used.
static void corruptIndexThenLoad(const std::string &contents) {
    seedIndex();
    CHECK(updateInstalledBackupPath("aaaa0001", "p1", kNew1));
    g_card.files["/bkp/backupData.json"] = std::vector<uint8_t>(contents.begin(), contents.end());
    BackupInstallInfo a = loadInstalledFromConfig("aaaa0001");
    CHECK(a.appNum == "aaaa0001");
    CHECK(pathOf(a, "p1") == kOld1);
}
static void test_corrupt_index_falls_back_to_previous_copy() {
    corruptIndexThenLoad("{\"Installed\":[{\"app");
}
static void test_empty_index_falls_back_to_previous_copy() { corruptIndexThenLoad(""); }

// Unchanged upstream behaviour, pinned: an unreadable index with no copy is reported, not
// silently replaced by a new one (which would drop every registered backup).
static void test_unreadable_index_without_copies_is_reported() {
    g_card = FakeCard{};
    g_card.dirs.insert("/bkp");
    std::string junk = "{\"Installed\":[{\"app";
    g_card.files["/bkp/backupData.json"] = std::vector<uint8_t>(junk.begin(), junk.end());
    BackupInstallInfo c{"cccc0003", "/fw/third.bin", "third", {{"SPIFFS", "spiffs", ""}}};
    CHECK(!saveInstalledToConfig(c));
    const std::vector<uint8_t> &now = g_card.files["/bkp/backupData.json"];
    CHECK(std::string(now.begin(), now.end()) == junk);
}

// ---------------------------------------------------------------------------------------
// backupPartition(): the backup file is written, then its link is recorded in the index.
// Complete success, a saved file whose link could not be recorded, and failure must be told
// apart, and a saved file is never removed because its link could not be recorded.
static const char *kNext1 = "/bkp/aaaa0001-app/SPIFFS.p1.2.bin";
static const char *kNext2 = "/bkp/aaaa0001-app/SPIFFS.p2.2.bin";

// seedIndex(), plus partitions p1 and p2 (flash holds 0x55) and their existing backups
// kOld1/kOld2 on the card, so new backups are named kNew1/kNew2.
static FakeCard seedBackupFixture() {
    seedIndex();
    g_parts.clear();
    addPart("p1", 0x10000);
    addPart("p2", 0x20000);
    std::fill(g_flash.begin(), g_flash.end(), 0x55);
    g_card.dirs.insert("/bkp/aaaa0001-app");
    putFile(kOld1, kSize, 0x11);
    putFile(kOld2, kSize, 0x22);
    g_errors.clear();
    g_messages.clear();
    return g_card;
}

static bool shown(const std::string &text) {
    for (const std::vector<std::string> *log : {&g_errors, &g_messages})
        for (const std::string &m : *log)
            if (m.find(text) != std::string::npos) return true;
    return false;
}

static bool holdsBackup(const char *path) {
    auto it = g_card.files.find(path);
    return it != g_card.files.end() && it->second == std::vector<uint8_t>(kSize, 0x55);
}

// Control: the file is written and linked, and no error is shown.
static void test_backup_saved_and_linked() {
    seedBackupFixture();
    CHECK(backupPartition("aaaa0001", "p1", "SPIFFS") == kNew1);
    CHECK(holdsBackup(kNew1));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kNew1);
    CHECK(g_errors.empty());
    CHECK(shown("Backup saved"));
}

// Room for the backup file but not for a new index copy: the file is kept and named to the
// user, the index keeps its previous link, and an error is shown instead of plain success.
static void test_backup_kept_and_named_when_index_update_fails() {
    FakeCard seed = seedBackupFixture();
    g_freeBytes = kSize + 40;
    String path = backupPartition("aaaa0001", "p1", "SPIFFS");
    g_freeBytes = -1;
    CHECK(path == kNew1);
    CHECK(holdsBackup(kNew1));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
    CHECK(!g_errors.empty());
    CHECK(shown(kNew1));
    // The next backup takes the next name and leaves the unlinked file alone.
    CHECK(backupPartition("aaaa0001", "p1", "SPIFFS") == kNext1);
    CHECK(holdsBackup(kNew1));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kNext1);
}

// The pre-delete backup counts as done only once every link is recorded. Saved but unlinked
// files are kept.
static void test_backup_all_fails_when_links_are_not_recorded() {
    FakeCard seed = seedBackupFixture();
    bool ok;
    {
        RenameFailure f([](const std::string &, const std::string &to) { return to == kIndexOld; });
        ok = backupAllPartitionsForApp("aaaa0001");
    }
    CHECK(!ok);
    CHECK(holdsBackup(kNew1));
    CHECK(holdsBackup(kNew2));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(backupAllPartitionsForApp("aaaa0001")); // once the index can be updated
    BackupInstallInfo a = loadInstalledFromConfig("aaaa0001");
    CHECK(pathOf(a, "p1") == kNext1);
    CHECK(pathOf(a, "p2") == kNext2);
}

// The card acknowledges every write but loses the final buffer at close (File::close()
// cannot report a failed flush): the short file is removed, the backup fails and the index
// keeps its previous link.
static void test_backup_fails_when_file_is_cut_short() {
    FakeCard seed = seedBackupFixture();
    g_lostTail = 512;
    String path = backupPartition("aaaa0001", "p1", "SPIFFS");
    g_lostTail = 0;
    CHECK(path.isEmpty());
    CHECK(shown("Backup failed"));
    CHECK(!g_card.files.count(kNew1));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
}

// Makes read opens of the matching files fail while in scope.
struct ReadOpenFailure {
    explicit ReadOpenFailure(std::function<bool(const std::string &)> fails) {
        g_readOpenFails = std::move(fails);
    }
    ~ReadOpenFailure() { g_readOpenFails = nullptr; }
};

// The new backup file can't be reopened to check it. That doesn't show it is incomplete, so
// it is kept and named; but it is unverified, so it is neither recorded nor shown as saved.
static void test_backup_kept_and_named_when_it_cannot_be_reopened() {
    FakeCard seed = seedBackupFixture();
    String path;
    {
        ReadOpenFailure f([](const std::string &p) { return p == kNew1; });
        path = backupPartition("aaaa0001", "p1", "SPIFFS");
    }
    CHECK(path == kNew1);
    CHECK(holdsBackup(kNew1));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
    CHECK(pathOf(loadInstalledFromConfig("aaaa0001"), "p1") == kOld1);
    CHECK(!g_errors.empty());
    CHECK(g_messages.empty()); // no plain "Backup saved"
    CHECK(shown(kNew1));
}

// Before a delete, an unverified backup counts as failed, and its files are kept.
static void test_backup_all_fails_when_a_backup_is_unverified() {
    FakeCard seed = seedBackupFixture();
    bool ok;
    {
        ReadOpenFailure f([](const std::string &p) { return p == kNew1 || p == kNew2; });
        ok = backupAllPartitionsForApp("aaaa0001");
    }
    CHECK(!ok);
    CHECK(holdsBackup(kNew1));
    CHECK(holdsBackup(kNew2));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
}

// Control: a flash read error fails the backup without touching the index.
static void test_backup_fails_on_flash_read_error() {
    FakeCard seed = seedBackupFixture();
    g_flashReadFails = true;
    String path = backupPartition("aaaa0001", "p1", "SPIFFS");
    g_flashReadFails = false;
    CHECK(path.isEmpty());
    CHECK(shown("Backup failed"));
    CHECK(!g_card.files.count(kNew1));
    CHECK(g_card.files[kIndex] == seed.files.at(kIndex));
}

int main() {
    struct {
        const char *name;
        void (*fn)();
    } tests[] = {
        {"restore_partition_missing_target_fails",              test_restore_partition_missing_target_fails       },
        {"restore_last_missing_file_fails_before_writing",
         test_restore_last_missing_file_fails_before_writing                                                      },
        {"restore_last_missing_partition_fails_before_writing",
         test_restore_last_missing_partition_fails_before_writing                                                 },
        {"restore_last_happy_path",                             test_restore_last_happy_path                      },
        {"restore_last_skips_partition_never_backed_up",        test_restore_last_skips_partition_never_backed_up },
        {"index_survives_power_loss_at_every_step",             test_index_survives_power_loss_at_every_step      },
        {"index_survives_two_power_losses",                     test_index_survives_two_power_losses              },
        {"index_full_card_fails_and_keeps_index",               test_index_full_card_fails_and_keeps_index        },
        {"first_index_write_interrupted_twice",                 test_first_index_write_interrupted_twice          },
        {"corrupt_index_falls_back_to_previous_copy",           test_corrupt_index_falls_back_to_previous_copy    },
        {"empty_index_falls_back_to_previous_copy",             test_empty_index_falls_back_to_previous_copy      },
        {"unreadable_index_without_copies_is_reported",         test_unreadable_index_without_copies_is_reported  },
        {"only_new_copy_survives_later_updates",                test_only_new_copy_survives_later_updates         },
        {"only_new_copy_kept_when_its_rename_fails",            test_only_new_copy_kept_when_its_rename_fails     },
        {"corrupt_index_with_new_copy_survives_updates",        test_corrupt_index_with_new_copy_survives_updates },
        {"corrupt_index_with_old_copy_survives_updates",        test_corrupt_index_with_old_copy_survives_updates },
        {"failed_final_rename_then_updates",                    test_failed_final_rename_then_updates             },
        {"failed_backup_rename_keeps_index",                    test_failed_backup_rename_keeps_index             },
        {"lost_write_fails_and_keeps_index",                    test_lost_write_fails_and_keeps_index             },
        {"backup_saved_and_linked",                             test_backup_saved_and_linked                      },
        {"backup_kept_and_named_when_index_update_fails",       test_backup_kept_and_named_when_index_update_fails},
        {"backup_all_fails_when_links_are_not_recorded",        test_backup_all_fails_when_links_are_not_recorded },
        {"backup_fails_when_file_is_cut_short",                 test_backup_fails_when_file_is_cut_short          },
        {"backup_fails_on_flash_read_error",                    test_backup_fails_on_flash_read_error             },
        {"backup_kept_and_named_when_it_cannot_be_reopened",
         test_backup_kept_and_named_when_it_cannot_be_reopened                                                    },
        {"backup_all_fails_when_a_backup_is_unverified",        test_backup_all_fails_when_a_backup_is_unverified },
    };
    int failedTests = 0;
    for (auto &t : tests) {
        int before = g_failures;
        auto start = std::chrono::steady_clock::now();
        t.fn();
        auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        bool ok = g_failures == before;
        if (!ok) failedTests++;
        std::printf("%s %s (%ld ms)\n", ok ? "ok  " : "FAIL", t.name, (long)ms.count());
    }
    std::printf("%d of %zu tests failed\n", failedTests, sizeof(tests) / sizeof(tests[0]));
    return failedTests ? 1 : 0;
}
