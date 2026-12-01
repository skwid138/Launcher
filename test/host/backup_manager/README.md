# backup_manager host tests

These tests compile `src/backup_manager.cpp` and `backup_manager.h` **unmodified**, against small fakes in `fakes/`, and run behaviour tests on macOS or Linux. The fakes cover:
- an in-memory SD card with power-loss and full-card injection;
- flash and `esp_partition`;
- display stubs.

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

## SD model assumptions

These are deliberate simplifications, **not** claims about FAT durability:
- bytes persist in write order;
- a truncating open empties the file at once;
- `rename` is atomic and fails if the destination exists;
- a power cut is an exception raised at a chosen mutating step.

FAT directory and allocation-table updates, controller write caching and torn sectors are not modelled. They need fault injection on hardware.
