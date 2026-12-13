# lifecycle host tests

These tests compile `src/lifecycle/*.cpp` **unmodified** with `-DLAUNCHER_LIFECYCLE=1`, AddressSanitizer and UBSan, against the fakes in `fakes.h`, and run behaviour and fault-injection tests on macOS or Linux.

```sh
git submodule update --init lib/ArduinoJson
test/host/lifecycle/run.sh                  # this tree
test/host/lifecycle/run.sh /path/to/tree    # any tree with src/lifecycle
test/host/lifecycle/run.sh . /path/to/ArduinoJson/src
LC_RUNS=5000 LC_SEED=7 test/host/lifecycle/run.sh   # a deeper seeded search
```

- **Needs:** a C++17 compiler with AddressSanitizer and UBSan, and the ArduinoJson sources.
- **Exit status:** 0 when every test passes, 1 when any test fails, 2 when the build fails or inputs are missing.
- **Run time:** about 40 seconds; the exhaustive power-cut searches take most of it.
- PlatformIO ignores this folder.

## What runs

| File | Covers |
|---|---|
| `test_lifecycle.cpp` | SHA-256 vectors, the layout policy (including the Cardputer ADV policy), the record ring (round trip, a cut at every step, a cut first write, corrupt, ambiguous, out-of-range fields), manifests (parsing, refusals, admission) |
| `test_lifecycle_flows.inc` | The switching flows: adoption, the save/install/restore milestone, fresh start, disable before capture, the durability barrier, SD revert, keep, restore choices, corrupt or missing generations, a lost latest copy never replaced by an older one, abort, recover, wrong owner, package problems, full card, failed or short captures, card removal, an NVS wipe, prune, discard, record wear, hashing failures, record or data writes the chip drops, a pinned copy swapped on the card, a copy from another partition shape, generation numbers never reused, launch refused with an operation recorded or mismatched owners |
| `test_lifecycle_faults.inc` | Every single power cut in a seven-step scenario, with and without SD revert of the session's writes, recovered by resume or abort, every saved file the step began with unchanged throughout; the same with torn bits; every cut during abort, recover and prune, each with and without SD revert; every removal of a confirmed prune refused by the card or reported done while the file stays, and every listing after the answer failing or hitting a pulled card that still reports itself present, each followed by a retry; seeded runs with up to three cuts per step (300 by default) |
| `test_lifecycle_prune.inc` | Prune's confirmation (declining removes and writes nothing; the list shown is what would go, with sizes; only the "Remove" line confirms) and its partial failures across two apps: a refused removal stops the prune, every copy reports what the card holds, a stale removal is never reported as done, copies that changed while the list was shown are left, a pulled card or an operation begun meanwhile removes nothing, the record is read again after the answer, a card pulled at any point (also with the device's sticky mount) is never reported as removed, exists() false negatives change nothing, a sidecar that can't be read again stops the prune, the latest copy's file is never offered, a planning error returns no list, unfinished copies are listed in order and unreadable ones are not offered, numbers on the card are read ignoring case (as FAT matches names), a sidecar removal the card reports failed is "unknown" rather than "file left", and a retry finishes |
| `test_lifecycle_guard.inc` | The legacy-path fence: unmanaged, managed, pending, setup, blocked and uninitialised modes; saved-state paths on the card |
| `test_lifecycle_gate.inc` | The image gate (the states and transitions in `lc_engine.h`): torn enable values, `0xE9` over garbage, a torn header disable, disable retries, the bootloader check failing after enabling, the pre-enable hook, phases that keep cycling, a record from another layout, a ring of eight |
| `test_lifecycle_generations.inc` | Saved generations: a copy, or the sidecar of one, that `exists()` can't see, that a listing misses, or that a stale record's number points at is never written over or removed; a failed listing writes nothing; an undone save never leaves a sidecar without its copy; a create that fails and may have made an entry leaves the name alone and the number unused; and a fault search over a save with saved copies on the card (every power cut with and without SD revert, every create, chunk and close failing, each also with removals refused, every listing failing), each followed by a retry |
| `test_lifecycle_review.inc` | Findings of the independent review: records older than the card or sharing it, save on a slot holding another app, an interrupted abort followed by the guest running, the slot disabled before the package is read, a written image finishing without its package, image headers for another chip, a target the bootloader never accepts, cuts in the first record write and in discard, a pulled card, failed captures leaving no files, erase errors, FatFs path aliases, fence overflow, table flags, the pinned record and fingerprint formats, the menu's rules, copies in an older state format, and guards the mutation runs left untested (a number already on the card, a card that filled up, ring copies erased only at their start, an older same-number pair, bytes after the last field, header bits a disable can't set, the Captured phase disabling first, data changed before enabling, the target's mark in a full table) |

The checks after every cut, before any recovery:
- **INV1:** a managed image the bootloader would start runs only on its own newest data, or on the data the owner chose for this step (a fresh start or a chosen generation).
- **INV2:** every app's newest data when the step began is live in flash, or in a copy the engine itself verifies and the record's latest mark for that app names (so "restore latest" finds exactly it).
- Nothing outside the managed app slot, the managed data slot and the record region changes.
- A recorded operation, once resumed, reaches the owner's outcome by itself; the step is run again only when the cut came before it was recorded, or after the owner aborted.

## Fault model (deliberate simplifications, not device claims)

- **Flash:** erase sets 4 KiB sectors to `0xFF`; program ANDs bytes (NOR 1 -> 0 only). Each sector erase and each program call is one step. A cut leaves half the sector erased, or a prefix of the bytes programmed (`TearMode::Bits`: plus one partially programmed byte), then stops. Programs and erases can also fail or be dropped without a cut.
- **SD:** files in a map, listed in reverse order (FAT lists in entry order; nothing may rely on it). Each create, write chunk, remove and directory creation is one step; a cut keeps a prefix of the file being written. Files are only ever created exclusively, as the device does with `open(O_CREAT | O_EXCL)` (FatFs `FA_CREATE_NEW`): a create is refused when the directory holds that name in any case, and nothing writes into an existing file. A create can fail before making anything, fail after making an empty entry (the device can't tell these apart), or fail at any chunk or at the close. A remove can also be refused, or reported done while the file stays; a listing can fail, or read as complete while missing a name; `exists()` can answer "absent" for a file that is there (on the device it is `fopen`-based); and with `stickyMount` a pulled card stays "present" while every access fails, as the device's mount does (no card detect). Prune and saves therefore take a name as free or gone only from a complete listing. Reads match names exactly (FAT would match them ignoring case). Free space can be counted in whole clusters. With SD revert, files written in the boot session of the cut return to their state at the session's start. **A clean reboot makes the session's writes durable**: that is the durability barrier's own assumption, not a property of real cards.
- **The bootloader's check** (`FakeCheck`) accepts an image when its first byte is `0xE9` and the slot holds a known package byte for byte; it stands in for `esp_image_verify`. Its header check accepts chip id 9 (ESP32-S3) and 1 to 16 segments.
- **Not modelled:** marginal cells that read differently later; FAT internals (a cut inside a FAT update can damage another file on the card, another app's copy included: verification then refuses that copy, but it is lost); card controller caching; concurrent writers; guests that write flash outside their own data; and the Launcher UI and legacy call sites outside `backup_manager.cpp` (their wiring is covered by the audit, not by these tests).

The power-cut scenarios use a scaled-down layout (the same roles, smaller slots) so that the exhaustive searches stay fast; the engine takes the layout as data.
