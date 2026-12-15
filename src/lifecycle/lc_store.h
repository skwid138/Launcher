// Managed fixed-slot lifecycle: the SD library (packages) and saved data generations.
//
//   /lc/pkg/<app id>/manifest.json   package manifest: stable app id, image digest, data shape,
//                                    state format, admission flags
//   /lc/pkg/<app id>/<image file>    the app image the manifest pins
//   /lc/state/<app id>/<gen>.bin     a raw copy of the managed data slot (gen: 8 hex digits)
//   /lc/state/<app id>/<gen>.json    its sidecar; a generation exists only when both verify
//
// The app id is the identity; file names, versions and display names are not. Copies are
// plaintext: use them only for state whose exposure on the card is acceptable.
#ifndef LAUNCHER_LC_STORE_H
#define LAUNCHER_LC_STORE_H

#include "lc_layout.h"
#include "lc_ports.h"
#include <vector>

namespace lc {

struct Manifest {
    AppId app;
    char name[33];
    char imageFile[65];
    uint32_t imageSize;
    Digest imageSha;
    char dataLabel[17];
    uint8_t dataSubtype;
    uint32_t dataSize;
    char dataFs[9]; // "littlefs", "spiffs" or "fat"
    Format format;  // the state format; generations restore only into the same format
    // Admission claims (all required in the file). They describe application persistence: the state
    // the guest's own code, and the libraries it links, keep and write. fsOnly: all of it is in the
    // declared data partition, mounted by that label (an unlabelled SPIFFS.begin() takes the first
    // SPIFFS partition, which may be another's); nvsState: some is in NVS; rawFlash: that code
    // writes or erases flash outside the data partition; selfUpdate: it changes an app image or the
    // boot selection. They do not describe the platform runtime's own writes (Arduino-ESP32: NVS
    // initialisation, its erase of the whole NVS partition on NO_FREE_PAGES or NEW_VERSION_FOUND,
    // the rollback mark-valid, a core dump on a panic). The policy admits those only one by one, as
    // listed on the host side for a pinned runtime the guest is built on, never as a general NVS or
    // flash exemption, and nothing unknown. That is a rule for whoever writes and reviews a guest's
    // admission declaration, not a check: this code reads only the four claims, and the host tool
    // checks only that a declaration states its basis.
    bool fsOnly;
    bool nvsState;
    bool rawFlash;
    bool selfUpdate;
};

struct Generation {
    uint32_t gen;
    Digest sha;
    uint32_t size;
    uint32_t session; // boot session it was written in
    Format format;
};

// The largest manifest file read; the loader's buffer keeps one more byte for a terminating NUL.
constexpr size_t kManifestMax = 1023;

// Parses and validates a manifest; `app` must match its app_id. Unknown keys are refused, and so
// is any text that is not exactly one strict JSON object (RFC 8259, valid UTF-8, no NUL, no
// repeated key) of at most kManifestMax bytes, so the device reads what a strict checker read.
Status parseManifest(const char *json, size_t len, const char *app, Manifest &out);
// parseManifest's first step: the number of keys in s[0..n) (all its objects' together) when it is
// exactly one RFC 8259 JSON object in valid UTF-8, with no NUL (raw or escaped), no unpaired surrogate
// escape, at most 32 levels deep and only JSON whitespace around it; -1 otherwise. It reads nothing
// past s[n - 1] and needs no NUL there. Declared here so host tests can pin its rules by themselves:
// ArduinoJson refuses much of the same text, which would hide a weakened rule behind it.
long strictObjectKeys(const char *s, size_t n);
// The first increment admits only fsOnly && !nvsState && !rawFlash && !selfUpdate.
bool admitted(const Manifest &m);
// The package's data requirements match the managed data slot exactly.
bool dataShapeMatches(const Manifest &m, const Region &data);

bool hexToDigest(const char *hex, Digest &out);
void digestToHex(const Digest &d, char out[65]);

class Library {
public:
    Library(Storage &sd, Hasher &sha) : sd_(sd), sha_(sha) {}

    Status loadManifest(const char *app, Manifest &out);
    // Streams the image file: its size and SHA-256 must match the manifest.
    Status verifyImageFile(const Manifest &m);
    // Streams the image file to `sink` (no checks; the caller verifies what it wrote).
    Status readImage(const Manifest &m, ByteSink &sink);

    // A generation verifies when its sidecar parses, names `app`, the data slot's shape and a
    // known format, and its file has the sidecar's size and SHA-256 (read in full).
    Status verifyGeneration(const char *app, uint32_t gen, const Region &data, Generation &out);
    // The sidecar's checks alone (its copy file is not read).
    Status readSidecar(const char *app, uint32_t gen, const Region &data, Generation &out);
    // Every generation number with a sidecar file, ascending (not verified).
    bool listGenerations(const char *app, std::vector<uint32_t> &out);
    // The highest number among `app`'s files (copies and sidecars, verified or not, names in any
    // case); 0 if none. False when the directory can't be listed, also when it isn't there.
    bool highestNumber(const char *app, uint32_t &top);
    // Numbers of copies without a sidecar (failed attempts: never generations), ascending.
    bool unfinishedCopies(const char *app, std::vector<uint32_t> &out);
    // The size of copy `gen`'s file, by reading it in full.
    bool copySize(const char *app, uint32_t gen, uint32_t &size);
    // Streams generation `gen`'s file to `sink` (no checks).
    Status readGeneration(const char *app, uint32_t gen, ByteSink &sink, uint32_t &size);

    // Writes a new generation from `src` (data.size bytes whose SHA-256 is `sha`), reads the file
    // back and checks it, then writes and checks the sidecar. Goes ahead only when a complete
    // listing shows neither of the number's files (a failed listing refuses it), and creates both
    // exclusively (Storage::create), so a file already there is never written over. On failure it
    // removes only files it created itself, the sidecar first and the copy once the sidecar is
    // gone; a file whose create was refused or uncertain is left alone.
    Status writeGeneration(
        const char *app, uint32_t gen, const Format &format, const Region &data, ByteSource &src,
        const Digest &sha, uint32_t session
    );
    // Removes the sidecar, then the copy, each only once a complete listing shows the step before
    // it done. True only when a listing afterwards shows neither file. `sidecarGone`, if given, is
    // set when the sidecar's removal was reported done and a listing then showed it gone (or there
    // was none): only then is a copy left behind known to have lost its sidecar.
    bool removeGeneration(const char *app, uint32_t gen, bool *sidecarGone = nullptr);
    // Which of `gen`'s two files a complete listing of the app's directory shows (names compared
    // ignoring case, as FAT does). False when the listing fails: nothing is known then.
    bool filesOnCard(const char *app, uint32_t gen, bool &sidecar, bool &copy);

    static void genPath(char *out, const char *app, uint32_t gen, const char *ext);

private:
    Status gone(Status s);
    Status dropFile(const char *path);
    Status readSmall(const char *path, char *buf, size_t cap, size_t &len);
    Status hashFile(const char *path, Digest &d, uint32_t &size);
    Storage &sd_;
    Hasher &sha_;
};

} // namespace lc

#endif
