# Boot screen shortcut host tests

These tests compile `src/boot_shortcut.h` **unmodified** and run on macOS or Linux. No fakes, libraries or submodules are needed.

```sh
test/host/boot_shortcut/run.sh                  # this tree
test/host/boot_shortcut/run.sh /path/to/tree    # any tree with src/boot_shortcut.h
```

- **Needs:** a C++17 compiler with AddressSanitizer and UBSan.
- **Exit status:** 0 when every test passes, 1 when any test fails, 2 when the build fails.
- PlatformIO ignores this folder: `pio test` only picks up `test/test_*` suites.
- The whole suite takes a few seconds, mostly the sanitizer build.
- Not run in CI; run it by hand.

## What is tested

**Unit tests** of the shortcut helpers:
- `launcherBootShortcutIndex()` maps keys exactly as the boot screen's inline code did in 3.1.0, for every key value, with and without Enter.
- `LauncherBootShortcutLatch` keeps nothing until armed, keeps only shortcuts of installed apps, keeps the first one, gives it out once ahead of the live key, and drops it when disarmed or re-armed or when Enter follows.

**A timing model** of the two loops that meet at the boot screen, driven by a 1 ms fake clock and scripted key presses:
- the input task, `taskInputHandler()`: polls every 10 ms; while a key event is pending it skips polls until more than 75 ms have passed since the last poll that ran, then clears the unread keystroke (`resetGlobals()`) and polls the keypad;
- the boot screen loop in `setup()`: each frame draws (ending in `initDisplay()`'s 50 ms delay), checks Enter, reads the keyboard once, then waits 10 ms, for 1 s + `bootTimer` s.

The model has two keypads:
- **fifo**, like the Cardputer ADV's TCA8418: presses queue until drained, and a key is reported by its press event only;
- **matrix**, like the original Cardputer's keyboard: a held key is reported on every poll.

Most scenarios run both orders of two tasks due in the same millisecond. They run with the change and, where useful, without it: 3.1.0's input handling, with the latch off. The 3.1.0 set-up order isn't modelled.

| Test | Checks |
|---|---|
| `early_press_boots_at_first_frame` | A digit pressed after the input task starts but before the first frame reads the keyboard boots its app at the first read. |
| `early_press_was_lost_in_310` | Without the latch, that press is cleared before the first read. |
| `press_between_frames_every_phase` | Frames of 60–500 ms (some not a multiple of the 10 ms poll), every 1 ms phase, taps of 15–400 ms: the app boots exactly once, within a frame and a poll. Whenever 3.1.0 acted, the change does the same, no later. Without the latch, the fifo keypad misses about (T − 80)/T of short taps, the reported symptom. |
| `held_press_boots_once` | A held digit boots once. After the boot screen is left, the latch stays empty. |
| `repeated_presses_boot_once` | Repeated taps boot once. Of two digits, the first one counts. |
| `timeout_without_press` | With no key, the boot screen ends at the first frame past 1 s + `bootTimer` s (1 s without boot-to-app), then boots the current app only when boot-to-app is on and an app is installed. |
| `invalid_keys` | Digits of apps that aren't installed, letters and `` ` `` are never kept. When read live, they still take the any-key path. An unread one doesn't block a later valid digit. |
| `enter_wins_and_drops_a_saved_digit` | An Enter held at a frame still opens the Launcher ahead of a kept digit, and the digit is dropped there. |
| `quick_enter_drops_a_saved_digit` | An Enter tap no frame sees as held (fifo: press and release drained together) drops a kept digit, so neither acts, as in 3.1.0. A later digit still boots. A matrix keypad never reports such a tap. |
| `no_apps_installed` | With no app installed, digits stay ordinary keys. |

## Limits

- Only the shortcut code is the real one. The loops are a model written from the 3.1.0 source (`src/main.cpp`, `include/globals.h`, `boards/m5stack-cardputer/interface.cpp`). Task scheduling, drawing time and keypad timing are parameters, not measurements.
- Only the Cardputer's input handler is modelled. The latch is built for every `HAS_KEYBOARD` or `USE_CARDKB2` board, and those boards' own key handlers aren't modelled: for example T-Deck, T-Deck Pro, T-LoRa Pager, Tab5 and CardKB2.
- The e-paper branch of the input task, touch shortcuts and the RTOS lock itself are not modelled.
- `setup()`'s glue around the latch is mirrored, not compiled: saving before the clear, arming before the input task, the frame's `take()` call and disarming at `Launcher:`. Drift there isn't caught.
- A digit pressed after the last frame's read, just before the countdown ends, is not read, as in 3.1.0. The current app boots.
- The keypad set-up (`_post_setup_gpio()`) discards earlier presses, and only hardware can show what a press does before the input task starts.
