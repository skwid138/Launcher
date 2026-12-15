// Legacy-path wiring: compiles src/backup_manager.cpp unmodified, with LAUNCHER_LIFECYCLE, against
// the backup_manager fakes, and the real fence decisions (lc_guard.cpp). Checks that stock
// restore and backup entry points refuse a managed device's protected ranges before touching
// flash or the card, and still work on an unmanaged device.
#include "SD.h"
#include "backup_manager.h"
#include "deadline.h"
#include "display.h"
#include "esp_flash.h"
#include "lc_guard.h"
#include "partition_table_model.h"
#include <ArduinoJson.h>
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
static std::vector<uint8_t> g_flash(0x80000, 0x55);
static std::vector<esp_partition_t> g_parts;
static std::vector<std::string> g_refusals;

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

// The fence wrappers lc_device.cpp provides on the device, here over the real decisions.
bool lcAllowRangeWrite(uint32_t a, uint32_t n, const char *who) {
    bool ok = lc::fenceRangeWrite(lc::fence(), a, n);
    if (!ok) g_refusals.push_back(who);
    return ok;
}
bool lcAllowBackupRead(uint32_t a, uint32_t n, const char *who) {
    bool ok = lc::fenceBackupRead(lc::fence(), a, n);
    if (!ok) g_refusals.push_back(who);
    return ok;
}

static int g_failures = 0;
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                           \
            g_failures++;                                                                                    \
        }                                                                                                    \
    } while (0)

// The scaled C/S2 layout of the lifecycle tests: resident data at 0x30000, managed data
// ("spiffs") at 0x60000, the record at 0x68000; "spare" at 0x70000 is unprotected.
static const lc::Region kRegions[] = {
    {"nvs",     0x01, 0x02, 0x9000,  0x5000,  lc::Role::System     },
    {"otadata", 0x01, 0x00, 0xE000,  0x2000,  lc::Role::System     },
    {"app0",    0x00, 0x20, 0x10000, 0x10000, lc::Role::Launcher   },
    {"meshco",  0x00, 0x10, 0x20000, 0x10000, lc::Role::Resident   },
    {"mcdata",  0x01, 0x82, 0x30000, 0x8000,  lc::Role::Resident   },
    {"bitpir",  0x00, 0x11, 0x40000, 0x20000, lc::Role::ManagedApp },
    {"spiffs",  0x01, 0x82, 0x60000, 0x4000,  lc::Role::ManagedData},
    {"lcrec",   0x40, 0x00, 0x68000, 0x8000,  lc::Role::Record     },
};
static const lc::Policy kPolicy = {kRegions, 8, 0x80000, 8};

static void setFence(lc::LayoutState state, lc::RecordLoad record) {
    lc::ManagedLayout l = {kRegions[5], kRegions[6], kRegions[7], 8};
    lc::buildFence(lc::fence(), state, l, kPolicy, record, false, true);
}

static void addPart(const char *label, uint32_t addr, uint32_t size) {
    esp_partition_t p{};
    p.address = addr;
    p.size = size;
    std::strncpy(p.label, label, 16);
    g_parts.push_back(p);
}

static void seed() {
    g_card = FakeCard{};
    g_card.dirs.insert("/bkp");
    g_parts.clear();
    addPart("mcdata", 0x30000, 0x8000);
    addPart("spiffs", 0x60000, 0x4000);
    addPart("lcrec", 0x68000, 0x8000);
    addPart("spare", 0x70000, 0x4000);
    std::fill(g_flash.begin(), g_flash.end(), 0x55);
    g_errors.clear();
    g_refusals.clear();
    g_card.files["/bkp/x.bin"] = std::vector<uint8_t>(0x4000, 0x11);
}

static bool untouched() {
    for (uint8_t b : g_flash)
        if (b != 0x55) return false;
    return true;
}

static void test_managed_restores_into_protected_ranges_are_refused_before_any_write() {
    for (lc::RecordLoad rl : {lc::RecordLoad::Ok, lc::RecordLoad::Blank, lc::RecordLoad::Corrupt}) {
        seed();
        setFence(lc::LayoutState::Managed, rl);
        CHECK(
            !restorePartitionFromBackup("spiffs", "/bkp/x.bin")
        ); // the managed data slot (skwid138/cardputer-lab#77)
        CHECK(!restorePartitionFromBackup("mcdata", "/bkp/x.bin")); // the resident's data
        CHECK(!restorePartitionFromBackup("lcrec", "/bkp/x.bin"));  // the record, matched by label
        CHECK(!restorePartitionFromBackupDirect("spiffs", "/bkp/x.bin", 0x60000, 0x4000));
        CHECK(!restorePartitionFromBackupDirect("x", "/bkp/x.bin", 0x5F000, 0x2000)); // straddling
        CHECK(untouched());
        CHECK(g_refusals.size() == 5);
    }
}

static void test_managed_unprotected_ranges_still_restore_unless_blocked() {
    seed();
    setFence(lc::LayoutState::Managed, lc::RecordLoad::Ok);
    CHECK(restorePartitionFromBackup("spare", "/bkp/x.bin"));
    CHECK(g_flash[0x70000] == 0x11);
    seed();
    setFence(lc::LayoutState::Managed, lc::RecordLoad::Ambiguous); // blocked: nothing writes
    CHECK(!restorePartitionFromBackup("spare", "/bkp/x.bin"));
    CHECK(untouched());
}

static void test_legacy_backup_of_the_managed_data_is_refused() {
    seed();
    setFence(lc::LayoutState::Managed, lc::RecordLoad::Ok);
    size_t files = g_card.files.size();
    CHECK(backupPartition("aaaa0001", "spiffs", "SPIFFS").isEmpty());
    CHECK(g_card.files.size() == files);                               // nothing written to the card
    CHECK(!backupPartition("aaaa0001", "mcdata", "SPIFFS").isEmpty()); // other data: still allowed
}

static void test_unmanaged_devices_restore_as_stock() {
    seed();
    setFence(lc::LayoutState::Unmanaged, lc::RecordLoad::Blank);
    CHECK(restorePartitionFromBackup("spiffs", "/bkp/x.bin"));
    CHECK(g_flash[0x60000] == 0x11);
    CHECK(g_refusals.empty());
}

static void test_an_uninitialised_fence_refuses() {
    seed();
    lc::fence() = lc::FenceState();
    CHECK(!restorePartitionFromBackup("spare", "/bkp/x.bin"));
    CHECK(backupPartition("aaaa0001", "spiffs", "SPIFFS").isEmpty());
    CHECK(untouched());
}

int main() {
    if (!armDeadline()) return 2;
    struct {
        const char *name;
        void (*fn)();
    } tests[] = {
        {"managed_restores_into_protected_ranges_are_refused_before_any_write",
         test_managed_restores_into_protected_ranges_are_refused_before_any_write                                                },
        {"managed_unprotected_ranges_still_restore_unless_blocked",
         test_managed_unprotected_ranges_still_restore_unless_blocked                                                            },
        {"legacy_backup_of_the_managed_data_is_refused",                        test_legacy_backup_of_the_managed_data_is_refused},
        {"unmanaged_devices_restore_as_stock",                                  test_unmanaged_devices_restore_as_stock          },
        {"an_uninitialised_fence_refuses",                                      test_an_uninitialised_fence_refuses              },
    };
    int failed = 0;
    for (auto &t : tests) {
        int before = g_failures;
        t.fn();
        bool ok = g_failures == before;
        failed += !ok;
        std::printf("%s legacy_%s\n", ok ? "PASS" : "FAIL", t.name);
    }
    std::printf("%d of %zu legacy wiring tests failed\n", failed, sizeof tests / sizeof tests[0]);
    return failed ? 1 : 0;
}
