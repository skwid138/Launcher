# backup_manager host tests

These tests compile `src/backup_manager.cpp` and `backup_manager.h` **unmodified**, against small fakes in `fakes/`, and run behaviour tests on macOS or Linux. The fakes cover:
- an in-memory SD card with power-loss and full-card injection;
- flash and `esp_partition`;
- display stubs that record the messages shown.

```sh
git submodule update --init lib/ArduinoJson
test/host/backup_manager/run.sh                  # this tree
test/host/backup_manager/run.sh /path/to/tree    # any tree with src/backup_manager.{cpp,h}
```

- **Needs:** a C++17 compiler with AddressSanitizer and UBSan, and the ArduinoJson sources (the `lib/ArduinoJson` submodule by default; pass a path as the second argument to use another copy).
- **Exit status:** 0 when every test passes, 1 when any test fails, 2 when the build fails.
- PlatformIO ignores this folder: `pio test` only picks up `test/test_*` suites.

## Tests

| Test | Covers | `main` @ `acf8920` |
|---|---|---|
| `restore_partition_missing_target_fails` | A restore to a missing partition reports success | fails |
| `restore_last_missing_file_fails_before_writing` | A missing backup file is skipped while the other partitions are overwritten | fails |
| `restore_last_missing_partition_fails_before_writing` | Same, for a missing partition | fails |
| `restore_last_happy_path` | control | passes |
| `restore_last_skips_partition_never_backed_up` | control (unchanged behaviour) | passes |
| `index_survives_power_loss_at_every_step` | Rewriting `backupData.json` in place loses the index on a power cut | fails |
| `index_survives_two_power_losses` | Recovery holds after a second cut | fails |
| `index_full_card_fails_and_keeps_index` | A short write is reported as success | fails |
| `first_index_write_interrupted_twice` | A cut during the first write leaves an index that is unreadable for good | fails |
| `corrupt_index_falls_back_to_previous_copy` | No previous copy to fall back to | fails |
| `empty_index_falls_back_to_previous_copy` | Same, for an index left empty | fails |
| `unreadable_index_without_copies_is_reported` | control: an unreadable index with no copy is reported, not replaced | passes |
| `only_new_copy_survives_later_updates` | Only `.new` is valid (a first write cut before its rename); later interrupted updates | fails |
| `only_new_copy_kept_when_its_rename_fails` | Same, when `.new` cannot be renamed into place: it must not be overwritten | fails |
| `corrupt_index_with_new_copy_survives_updates` | Unreadable index, valid `.new`; with and without failing renames | fails |
| `corrupt_index_with_old_copy_survives_updates` | Unreadable index, valid `.old`; with and without failing renames | fails |
| `failed_final_rename_then_updates` | The rename of `.new` to the index fails, then more updates | fails |
| `failed_backup_rename_keeps_index` | The rename of the index to `.old` fails | fails |
| `lost_write_fails_and_keeps_index` | The card acknowledges the new copy but keeps nothing | fails |
| `backup_saved_and_linked` | control: a backup file is written and linked, with no error | passes |
| `backup_kept_and_named_when_index_update_fails` | Room for the backup file but not the index: "Backup saved" is shown, and the file isn't named | fails |
| `backup_all_fails_when_links_are_not_recorded` | The pre-delete backup reports success although no link was recorded | fails |
| `backup_fails_when_file_is_cut_short` | The card loses the backup file's final buffer at close: reported as saved | fails |
| `backup_fails_on_flash_read_error` | control: a flash read error fails the backup and leaves the index alone | passes |
| `backup_kept_and_named_when_it_cannot_be_reopened` | The new backup file can't be reopened for checking: it is recorded and shown as saved without being verified | fails |
| `backup_all_fails_when_a_backup_is_unverified` | The pre-delete backup reports success while the backups are unverified | fails |

The last five index tests also fail on the first revision of the index fix (`65b1e0b`), which overwrote `.new` while it was the only current copy. The three failing `backup_*` tests above them also fail on its second revision (`53ea0ac`), which ignored the index result in `backupPartition()`. The last two also fail on its second and third revisions; the third (`1703f3e`) deleted a backup it could not reopen for checking. They only call the three-argument `backupPartition()`, so the harness still builds against trees without its optional fourth parameter.

Each test prints its run time. The whole suite takes a few seconds.

## SD model assumptions

These are deliberate simplifications, **not** claims about FAT durability:
- bytes persist in write order;
- a truncating open empties the file at once;
- `rename` is atomic and fails if the destination exists;
- a power cut is an exception raised at a chosen mutating step;
- four SD errors can be injected:
  - `g_renameFails`: a rename returns false and changes nothing;
  - `g_dropWrites`: writes report success but store nothing. This models a write the card acknowledged and then lost: Arduino's `File::close()` returns nothing, so it cannot report a failed flush.
  - `g_lostTail`: the last N bytes of each written file are dropped at `close()`, a final buffer the card acknowledged and lost.
  - `g_readOpenFails`: opening a matching existing file for reading fails, e.g. a transient error.
- The nested power-loss searches only cut inside the first two bytes of each file write (`CoarseWrites`). A strict prefix of a JSON document never parses, so later cut points only repeat the "partial file" state. `index_survives_power_loss_at_every_step` still cuts at every byte.

FAT directory and allocation-table updates, controller write caching and torn sectors are not modelled. They need fault injection on hardware.
