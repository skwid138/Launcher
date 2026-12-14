# ble_bonds host tests

These tests compile `src/ble_bonds.cpp` **unmodified** with AddressSanitizer and UBSan against an in-memory NVS (`fakes/`), and check how NimBLE bond records move between apps on macOS or Linux.

```sh
test/host/ble_bonds/run.sh                  # this tree
test/host/ble_bonds/run.sh /path/to/tree    # any tree with src/ble_bonds.cpp
```

- **Needs:** a C++17 compiler with AddressSanitizer and UBSan.
- **Exit status:** 0 when every test passes, 1 when any test fails, 2 when the build fails.
- PlatformIO ignores this folder.

## Fakes

- **NVS:** namespaces of keys in memory; writes apply at once (commit always succeeds); an erase of a whole namespace can be made to fail once. The `lnvs` helpers that `ble_bonds.cpp` calls are implemented over the same store, so `src/nvs_helpers.cpp` is not under test.
- **Partition table:** a list of app labels the test sets; installing or deleting an app is a change to that list.
- **Not modelled:** NVS space limits, power loss between steps, and the NimBLE stack itself: a "record" is an opaque blob.
