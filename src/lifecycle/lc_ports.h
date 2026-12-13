// Managed fixed-slot lifecycle: the narrow hardware interfaces the engine depends on.
// lc_device.cpp implements them on the ESP32; test/host/lifecycle implements them with fakes
// that inject power cuts, torn writes and SD faults.
#ifndef LAUNCHER_LC_PORTS_H
#define LAUNCHER_LC_PORTS_H

#include "lc_types.h"

namespace lc {

// Raw NOR flash at absolute addresses. erase() takes sector-aligned ranges; program() only
// clears bits (NOR 1 -> 0) and never erases.
class Flash {
public:
    virtual ~Flash() = default;
    virtual bool read(uint32_t addr, void *buf, size_t len) = 0;
    virtual bool erase(uint32_t addr, uint32_t len) = 0;
    virtual bool program(uint32_t addr, const void *buf, size_t len) = 0;
};

// The bootloader's own image check (esp_image_verify(ESP_IMAGE_VERIFY) on the device): header,
// chip id, segments, checksum and appended SHA-256. Used after enabling, never instead of the
// engine's digest check.
class ImageCheck {
public:
    virtual ~ImageCheck() = default;
    virtual bool bootable(uint32_t offset, uint32_t size) = 0;
    // A package's image header (esp_image_header_t, `len` bytes) is for this chip and revision
    // and plausible (segment count): checked before a switch is recorded.
    virtual bool headerOk(const uint8_t *header, size_t len) = 0;
};

// SHA-256. finish() returns false if any step failed: two failed hashes must never compare
// equal, so every caller treats false as "not verified".
class Hasher {
public:
    virtual ~Hasher() = default;
    virtual void begin() = 0;
    virtual void update(const uint8_t *data, size_t len) = 0;
    virtual bool finish(Digest &out) = 0;
};

// Streams bytes to a consumer; returns false to stop.
class ByteSink {
public:
    virtual ~ByteSink() = default;
    virtual bool put(const uint8_t *data, size_t len) = 0;
};

// Produces exactly `len` bytes per call; returns false on a read error.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual bool get(uint8_t *data, size_t len) = 0;
};

// The SD card, as far as the lifecycle needs it. Paths are absolute ("/lc/...").
// What these calls establish is limited: create() returning Written means the card accepted the
// bytes and the file was closed, not that they survive a power cut. A later read() in a boot that
// began from power-on is the only durability evidence the engine uses (the barrier).
class Storage {
public:
    virtual ~Storage() = default;
    virtual bool present() = 0;
    // Free bytes, or -1 when unknown.
    virtual int64_t freeBytes() = 0;
    // Not evidence that a file is absent: on the device an I/O error reads as "absent" too.
    virtual bool exists(const char *path) = 0;
    // Streams the whole file to `sink`; `size` receives the file size. False on any error.
    virtual bool read(const char *path, ByteSink &sink, uint32_t &size) = 0;
    // What create() did.
    enum class Created : uint8_t {
        Written, // made the file (no entry of that name was there), wrote every byte and closed it
        Partial, // made the file, but a write or the close failed: the file is this call's own
        Refused, // made nothing it can vouch for: an entry of that name is there, or the create
                 // itself failed (an entry may then be there or not). Not the caller's to remove.
    };
    // Exclusive creation, as open(O_CREAT | O_EXCL): makes `path` only when its directory holds no
    // entry of that name (FAT compares names ignoring case), writes `len` bytes from `src` and
    // closes it. Never truncates or writes into a file that is there, whatever exists() or a
    // listing said; there is no call that does.
    virtual Created create(const char *path, ByteSource &src, uint32_t len) = 0;
    virtual bool remove(const char *path) = 0;
    virtual bool makeDirs(const char *path) = 0;
    // Calls visit(name) for every entry name (not path) in `dir`; false if `dir` can't be read.
    class NameVisitor {
    public:
        virtual ~NameVisitor() = default;
        virtual void visit(const char *name) = 0;
    };
    // True only when the whole directory was read without an error: a listing cut short must
    // return false, because the lifecycle takes a name missing from a successful listing as proof
    // that the file is gone (exists() can't tell "absent" from "unreadable").
    virtual bool list(const char *dir, NameVisitor &visit) = 0;
};

} // namespace lc

#endif
