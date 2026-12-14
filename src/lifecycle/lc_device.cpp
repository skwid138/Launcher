// Managed fixed-slot lifecycle: the ESP32 side. Implements the ports on esp_flash, the SD card,
// PSA SHA-256 and esp_image_verify, builds the fence at boot, and gives legacy Launcher code its
// lcAllow* checks. Host tests never compile this file.
#if defined(LAUNCHER_LIFECYCLE)
#include "lc_device.h"
#include "ble_bonds.h"
#include "idf/launcher_platform.h"
#include "lc_guard.h"
#include "nvs_helpers.h"
#include "partition_table_model.h"
#include "sd_functions.h"
#include <FS.h>
#include <SD.h>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <esp_app_format.h>
#include <esp_attr.h>
#include <esp_flash.h>
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_system.h>
#include <globals.h>
#include <hal/efuse_hal.h>
#include <memory>
#include <new>
#include <psa/crypto.h>
#include <unistd.h>

namespace lc {

namespace {
class EspFlash : public Flash {
public:
    bool read(uint32_t a, void *b, size_t n) override { return esp_flash_read(nullptr, b, a, n) == ESP_OK; }
    bool erase(uint32_t a, uint32_t n) override { return esp_flash_erase_region(nullptr, a, n) == ESP_OK; }
    // CONFIG_SPI_FLASH_VERIFY_WRITE is off: the engine reads back everything it relies on.
    bool program(uint32_t a, const void *b, size_t n) override {
        return esp_flash_write(nullptr, b, a, n) == ESP_OK;
    }
};

class PsaSha : public Hasher {
public:
    void begin() override {
        // A hash left unfinished (a failed read) must not leak its operation.
        psa_hash_abort(&op_);
        ok_ = psa_crypto_init() == PSA_SUCCESS;
        op_ = psa_hash_operation_init();
        ok_ = ok_ && psa_hash_setup(&op_, PSA_ALG_SHA_256) == PSA_SUCCESS;
    }
    void update(const uint8_t *d, size_t n) override {
        ok_ = ok_ && psa_hash_update(&op_, d, n) == PSA_SUCCESS;
    }
    bool finish(Digest &out) override {
        size_t len = 0;
        ok_ = ok_ && psa_hash_finish(&op_, out.b, sizeof out.b, &len) == PSA_SUCCESS && len == sizeof out.b;
        if (!ok_) psa_hash_abort(&op_);
        return ok_;
    }

private:
    psa_hash_operation_t op_ = PSA_HASH_OPERATION_INIT;
    bool ok_ = false;
};

// This Launcher's esp_image_verify (IDF 6.1.1) runs here; the device's bootloader (the 3.0.0
// keyboot, IDF 5.5.4) checks the same structure at boot, so a mismatch between the two
// verifiers is a hardware question, not settled by this check.
class EspImageCheck : public ImageCheck {
public:
    bool bootable(uint32_t offset, uint32_t size) override {
        esp_image_metadata_t md;
        const esp_partition_pos_t pos = {.offset = offset, .size = size};
        return esp_image_verify(ESP_IMAGE_VERIFY, &pos, &md) == ESP_OK;
    }
    // The bootloader's chip and revision rules (bootloader_common_check_chip_validity).
    bool headerOk(const uint8_t *h, size_t len) override {
        esp_image_header_t hdr;
        if (len < sizeof hdr) return false;
        std::memcpy(&hdr, h, sizeof hdr);
        if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.segment_count == 0 ||
            hdr.segment_count > ESP_IMAGE_MAX_SEGMENTS)
            return false;
        if (hdr.chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) return false;
        const uint32_t rev = efuse_hal_chip_revision();
        return rev >= hdr.min_chip_rev_full && rev <= hdr.max_chip_rev_full;
    }
};

// The SD card through Launcher's mount (FatFs behind the ESP-IDF VFS). Written means only that the
// card took the bytes and FatFs closed the file; the engine reads everything back.
class SdStorage : public Storage {
public:
    // Stays true after the card is pulled: the slot has no card detect.
    bool present() override { return sdcardMounted || setupSdCard(); }
    int64_t freeBytes() override {
        uint64_t total = SDM.totalBytes(), used = SDM.usedBytes();
        return total >= used && total ? int64_t(total - used) : -1;
    }
    // fopen-based: an I/O error reads as "absent". Neither prune nor a save relies on it (lc_store).
    bool exists(const char *p) override { return present() && SDM.exists(p); }
    bool read(const char *p, ByteSink &sink, uint32_t &size) override {
        if (!present()) return false;
        File f = SDM.open(p, FILE_READ);
        if (!f || f.isDirectory()) return false;
        size = uint32_t(f.size());
        std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kSector]);
        bool ok = buf != nullptr;
        for (uint32_t done = 0; ok && done < size;) {
            size_t want = size - done < kSector ? size - done : kSector;
            size_t got = f.read(buf.get(), want);
            ok = got == want && sink.put(buf.get(), got);
            done += uint32_t(got);
        }
        f.close();
        return ok;
    }
    // Exclusive: open(O_CREAT | O_EXCL) becomes FatFs's FA_CREATE_NEW (vfs_fat.c fat_mode_conv),
    // and f_open makes the file only when its directory scan ends without the name (FR_NO_FILE):
    // a name that is there gives FR_EXIST, a read error fails the open, and nothing is truncated.
    // Arduino's File API can't say why an open failed and its close() reports nothing, so this
    // goes through the VFS directly, as list() does, and checks every write and the close (FatFs's
    // final sync). The buffer comes first: a failed allocation must not leave an empty file.
    Created create(const char *p, ByteSource &src, uint32_t len) override {
        const char *mount = present() ? SDM.mountpoint() : nullptr;
        if (!mount) return Created::Refused;
        char path[kPathMax + 16];
        const int n = std::snprintf(path, sizeof path, "%s%s", mount, p);
        if (n <= 0 || size_t(n) >= sizeof path) return Created::Refused;
        std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kSector]);
        if (!buf) return Created::Refused;
        const int fd = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0) return Created::Refused; // EEXIST, or an error: either way not ours
        bool ok = true;
        for (uint32_t done = 0; ok && done < len;) {
            const size_t chunk = len - done < kSector ? len - done : kSector;
            ok = src.get(buf.get(), chunk) && ::write(fd, buf.get(), chunk) == ssize_t(chunk);
            done += uint32_t(chunk);
        }
        ok = ::close(fd) == 0 && ok;
        return ok ? Created::Written : Created::Partial;
    }
    bool remove(const char *p) override { return present() && SDM.remove(p); }
    bool makeDirs(const char *p) override {
        if (!present()) return false;
        char path[kPathMax];
        size_t n = std::strlen(p);
        if (n >= sizeof path) return false;
        std::memcpy(path, p, n + 1);
        for (size_t i = 1; i <= n; ++i) {
            if (path[i] != '/' && path[i] != '\0') continue;
            char c = path[i];
            path[i] = '\0';
            if (!SDM.exists(path) && !SDM.mkdir(path)) return false;
            path[i] = c;
        }
        return true;
    }
    // Complete or false (lc_ports.h): the lifecycle takes a name missing from a successful listing
    // as proof that the file is gone. Arduino's directory iterator ends silently on an entry it
    // can't open or a failing readdir(), which would pass for a complete listing, so this reads
    // the directory through the VFS and checks errno (FatFs re-checks the card on opendir).
    bool list(const char *dir, NameVisitor &visit) override {
        const char *mount = present() ? SDM.mountpoint() : nullptr;
        if (!mount) return false;
        char path[kPathMax + 16];
        const int n = std::snprintf(path, sizeof path, "%s%s", mount, dir);
        if (n <= 0 || size_t(n) >= sizeof path) return false;
        DIR *d = opendir(path);
        if (!d) return false;
        bool ok = true;
        for (;;) {
            errno = 0;
            struct dirent *e = readdir(d);
            if (!e) {
                ok = errno == 0;
                break;
            }
            visit.visit(e->d_name);
        }
        return closedir(d) == 0 && ok;
    }
};

EspFlash g_flash;
PsaSha g_sha;
EspImageCheck g_check;
SdStorage g_sd;
ManagedLayout g_layout;
LayoutState g_state = LayoutState::Mismatch;
uint32_t g_session = 0;
} // namespace

// RTC slow memory keeps this counter across software resets and deep sleep, so the ids of those
// boots differ. The barrier passes only in a power-on boot, though, and after a power-on the
// counter's content is undefined: there the id rests on esp_random() alone, which is only
// pseudo-random with no entropy source running. A repeat is not expected but not ruled out; it
// would stall the barrier (never pass it: fail-safe), until a later power cycle draws another id.
RTC_NOINIT_ATTR static uint32_t s_boots;

// The barrier's boot fact. On the ESP32-S3, ESP_RST_POWERON is the chip reset (reason 0x01) that a
// power-on gives, but a chip brown-out or the super watchdog give it too (soc/reset_reasons.h), and
// whether the reset pin does is a hardware question: it shows that this boot was no software,
// deep-sleep, panic, USB or task, interrupt or RTC watchdog reset, not that the card lost power.
// That part is the owner's (off with USB unplugged, a wait, then on).
static bool bootedFromPowerOn() { return esp_reset_reason() == ESP_RST_POWERON; }

uint32_t session() {
    // Any value that differs between boots; zero is reserved for "none".
    if (!g_session) {
        ++s_boots;
        g_session = (esp_random() ^ (s_boots * 2654435761u)) | 1;
    }
    return g_session;
}

LayoutState deviceLayout(ManagedLayout &out) {
    out = g_layout;
    return g_state;
}

// Launcher stashes NimBLE bonds by partition label; in a fixed slot the label outlives the app,
// and one firmware's bond records can bootloop another (ble_bonds.h). Before an app becomes
// bootable in the managed slot, drop the slot's bonds unless they are that app's own. The app
// they belong to is kept in Launcher's NVS: after an NVS wipe nothing is left to drop anyway.
static bool bondsBeforeEnable(const char *app, void *) {
    if (lnvs::getString("l_lc", "bondapp", kIdMax) == app) return true;
    return launcherBleBondsForget(g_layout.app.label) && lnvs::setString("l_lc", "bondapp", app);
}

// Allocated on first use, so an unmanaged device carries none of it in RAM. The layout is fixed
// for the whole boot once resolved as managed.
Engine *deviceEngine() {
    if (g_state != LayoutState::Managed) return nullptr;
    static Engine *e = nullptr;
    if (!e) {
        e = new (std::nothrow)
            Engine(g_flash, g_sd, g_sha, g_check, g_layout, session(), bootedFromPowerOn());
        if (e) e->onEnable(bondsBeforeEnable, nullptr);
    }
    return e;
}

bool bondsOwnedBy(const char *app) { return lnvs::setString("l_lc", "bondapp", app); }

Storage &deviceStorage() { return g_sd; }
Hasher &deviceHasher() { return g_sha; }

void refreshFence() {
    LauncherPartitionTable table;
    String error;
    FenceState &f = fence();
    // The unchecked reader: a table stock Launcher's validation dislikes is still classified, so
    // a device without the record partition stays exactly stock.
    if (!launcherPartitionReadCurrentUnchecked(table, &error)) {
        // Can't tell whether the device is managed: fail closed.
        g_state = LayoutState::Mismatch;
        buildFence(f, g_state, g_layout, cardputerAdvPolicy(), RecordLoad::ReadError, false, false);
        return;
    }
    std::unique_ptr<TableEntry[]> entries(new (std::nothrow) TableEntry[table.entries.size() + 1]);
    if (!entries) {
        g_state = LayoutState::Mismatch;
        buildFence(f, g_state, g_layout, cardputerAdvPolicy(), RecordLoad::ReadError, false, false);
        return;
    }
    for (size_t i = 0; i < table.entries.size(); ++i) {
        const LauncherPartitionEntry &e = table.entries[i];
        entries[i] = TableEntry{e.type, e.subtype, e.offset, e.size, {0}, e.flags};
        std::memcpy(entries[i].label, e.label, sizeof entries[i].label);
    }
    g_state = resolveLayout(cardputerAdvPolicy(), entries.get(), table.entries.size(), g_layout);
    if (g_state != LayoutState::Managed) {
        buildFence(f, g_state, g_layout, cardputerAdvPolicy(), RecordLoad::Corrupt, false, false);
        return;
    }
    Engine *e = deviceEngine();
    if (!e) {
        buildFence(
            f, LayoutState::Mismatch, g_layout, cardputerAdvPolicy(), RecordLoad::ReadError, false, false
        );
        return;
    }
    RecordLoad rl = e->load();
    buildFence(f, g_state, g_layout, cardputerAdvPolicy(), rl, e->record().pending(), e->launchAllowed());
}

} // namespace lc

static bool report(bool ok, const char *what, const char *who) {
    if (!ok) launcherConsolePrintf("Managed slots: refused %s (%s)\n", what, who ? who : "?");
    return ok;
}

bool lcAllowRangeWrite(uint32_t addr, uint32_t len, const char *who) {
    return report(lc::fenceRangeWrite(lc::fence(), addr, len), "flash write", who);
}
bool lcAllowTableWrite(const char *who) {
    return report(lc::fenceTableWrite(lc::fence()), "table write", who);
}
bool lcAllowBootSelect(uint8_t subtype, const char *who) {
    return report(lc::fenceBootSelect(lc::fence(), subtype), "boot selection", who);
}
bool lcAllowBootClear(const char *who) { return report(lc::fenceBootClear(lc::fence()), "boot clear", who); }
bool lcAllowAutoLaunch() {
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    int subtype = boot && boot->type == ESP_PARTITION_TYPE_APP ? int(boot->subtype) : -1;
    return report(lc::fenceAutoLaunch(lc::fence(), subtype), "auto-launch", "countdown");
}
bool lcAllowInstall(const char *who) { return report(lc::fenceInstall(lc::fence()), "install", who); }
bool lcAllowBackupRead(uint32_t addr, uint32_t len, const char *who) {
    return report(lc::fenceBackupRead(lc::fence(), addr, len), "legacy backup", who);
}
bool lcAllowSdPathChange(const char *path, const char *who) {
    return report(lc::fenceSdPathChange(lc::fence(), path), "change to saved state", who);
}
void lcFenceInit() { lc::refreshFence(); }

#endif
