// Host tests for the boot screen's app shortcuts: src/boot_shortcut.h, compiled unmodified from
// the tree under test, plus a timing model of the two loops that meet at the boot screen.
// See README.md.
#include "boot_shortcut.h"

#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

static int g_checks = 0;
static int g_failures = 0;

static bool check(bool ok, const char *what, int line, const std::string &context = "") {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failures <= 40) std::printf("  FAIL line %d: %s %s\n", line, what, context.c_str());
    }
    return ok;
}
#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_CTX(cond, ctx) check((cond), #cond, __LINE__, (ctx))

static std::vector<char> word(const char *s) { return std::vector<char>(s, s + std::char_traits<char>::length(s)); }

// ---------------------------------------------------------------------------------------------
// Unit tests

// Launcher 3.1.0's inline mapping (src/main.cpp:432-437 at 20f41f0), kept as the reference the
// shared helper must match for every key the boot screen used to act on.
static int mapping310(bool pressed, bool enter, const std::vector<char> &w) {
    if (!(pressed && !enter)) return -1; // anyKeyTriggered = key.pressed && !key.enter
    int appIndex = -1;
    if (!w.empty()) {
        char digit = w[0];
        if (digit >= '1' && digit <= '9') appIndex = digit - '1';
        else if (digit == '0') appIndex = 9;
    }
    return appIndex;
}

static void test_index_maps_digits_to_apps() {
    CHECK(launcherBootShortcutIndex(false, word("1")) == 0);
    CHECK(launcherBootShortcutIndex(false, word("5")) == 4);
    CHECK(launcherBootShortcutIndex(false, word("9")) == 8);
    CHECK(launcherBootShortcutIndex(false, word("0")) == 9);
    CHECK(launcherBootShortcutIndex(false, word("21")) == 1); // only the first key counts
    CHECK(launcherBootShortcutIndex(false, word("a")) == -1);
    CHECK(launcherBootShortcutIndex(false, word("/")) == -1); // '0' - 1
    CHECK(launcherBootShortcutIndex(false, word(":")) == -1); // '9' + 1
    CHECK(launcherBootShortcutIndex(false, word("`")) == -1);
    CHECK(launcherBootShortcutIndex(false, {}) == -1);
    CHECK(launcherBootShortcutIndex(true, word("1")) == -1); // Enter enters the Launcher instead
}

static void test_index_matches_310_for_every_key() {
    for (int c = -128; c < 128; ++c) {
        for (int enter = 0; enter < 2; ++enter) {
            std::vector<char> w(1, static_cast<char>(c));
            CHECK_CTX(
                launcherBootShortcutIndex(enter, w) == mapping310(true, enter, w),
                "c=" + std::to_string(c) + " enter=" + std::to_string(enter)
            );
        }
    }
    CHECK(launcherBootShortcutIndex(false, {}) == mapping310(true, false, {}));
}

static void test_latch_is_off_until_armed() {
    LauncherBootShortcutLatch latch;
    latch.save(false, word("1"));
    CHECK(latch.take(false, {}) == -1);
}

static void test_latch_keeps_only_installed_apps() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("4")); // app 4 of 3
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, word("0")); // app 10
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, word("x"));
    CHECK(latch.take(false, {}) == -1);
    latch.save(true, word("1")); // carries Enter
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, {});
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, word("3"));
    CHECK(latch.take(false, {}) == 2);
    latch.arm(10);
    latch.save(false, word("0"));
    CHECK(latch.take(false, {}) == 9);
}

static void test_latch_gives_a_key_once() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("2"));
    CHECK(latch.take(false, {}) == 1);
    CHECK(latch.take(false, {}) == -1);
}

static void test_latch_keeps_the_first_key() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("2"));
    latch.save(false, word("3"));
    latch.save(false, word("1"));
    CHECK(latch.take(false, {}) == 1);
    latch.save(false, word("3")); // free again once taken
    CHECK(latch.take(false, {}) == 2);
    latch.save(false, word("1")); // index 0 is kept too
    latch.save(false, word("2"));
    CHECK(latch.take(false, {}) == 0);
}

static void test_invalid_key_does_not_block_a_valid_one() {
    LauncherBootShortcutLatch latch;
    latch.arm(2);
    latch.save(false, word("7"));
    latch.save(false, word("q"));
    latch.save(false, word("2"));
    CHECK(latch.take(false, {}) == 1);
}

static void test_disarming_drops_a_saved_key() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("1"));
    latch.arm(0);
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, word("1"));
    CHECK(latch.take(false, {}) == -1);
}

static void test_take_falls_back_to_the_live_key() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    CHECK(latch.take(false, word("2")) == 1); // nothing kept: the live key
    CHECK(latch.take(false, word("7")) == 6); // not checked against the apps here, as in 3.1.0
    latch.save(false, word("1"));
    CHECK(latch.take(false, word("3")) == 0); // the kept key comes first
    CHECK(latch.take(false, {}) == -1);
}

static void test_enter_drops_a_saved_key() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("1"));
    CHECK(latch.take(true, word("(")) == -1); // the live key carries Enter
    CHECK(latch.take(false, {}) == -1);
    latch.save(false, word("1"));
    latch.save(true, word("(")); // an unread Enter
    CHECK(latch.take(false, {}) == -1);
    latch.save(true, word("1(")); // a digit and Enter in one keystroke
    CHECK(latch.take(false, {}) == -1);
    latch.save(true, word("("));
    latch.save(false, word("2")); // a digit after Enter is kept
    CHECK(latch.take(false, {}) == 1);
}

static void test_rearming_drops_a_saved_key() {
    LauncherBootShortcutLatch latch;
    latch.arm(3);
    latch.save(false, word("1"));
    latch.arm(3);
    CHECK(latch.take(false, {}) == -1);
}

// ---------------------------------------------------------------------------------------------
// Boot screen timing model.
//
// A 1 ms clock drives the two tasks that meet at the boot screen, written as in Launcher 3.1.0
// (20f41f0) plus this change:
//  - the input task, taskInputHandler (src/main.cpp:84-146): runs every 10 ms; after a key event
//    it skips polls until more than 75 ms have passed, then clears the key state (resetGlobals,
//    include/globals.h:135-145) and polls the keypad (InputHandler,
//    boards/m5stack-cardputer/interface.cpp:145-397). The change saves an unread shortcut into
//    the latch just before that clear.
//  - the boot screen loop (src/main.cpp:366-447): each frame draws (initDisplay, ending in a 50 ms
//    delay, src/display.cpp:234-372), checks Enter (SelPress), reads the key once, then waits
//    10 ms; it runs while now < start + 1000 + bootToApp * bootTimer * 1000.
// Only the shortcut code is the real one. The loops are a model of the source, not of the device:
// task scheduling, drawing time and the keypad's own timing are parameters here.

enum class Keypad {
    Fifo,  // Cardputer ADV (TCA8418): events queue in the chip until the input task drains them;
           // a key is reported by its press event only (interface.cpp:171-354).
    Matrix // original Cardputer (Keyboard library): the input task sees the keys held when it
           // polls, every poll (interface.cpp:356-385; LongPress is set on the boot screen).
};

struct Press {
    long at;   // ms
    char key;  // '\n' stands for Enter
    long hold; // ms until release
};

struct Scenario {
    Keypad keypad = Keypad::Fifo;
    bool latch = true; // false: 3.1.0 as released
    bool taskFirst = true; // which task runs first when both are due in the same millisecond
    int apps = 3;
    bool bootToApp = true;
    int bootTimer = 4;
    long taskStart = 0;    // input task created
    long screenStart = 150; // boot screen loop starts (`int i = launcherMillis()`)
    long work = 20;        // per-frame drawing before initDisplay's 50 ms delay
    std::vector<Press> presses;
};

enum class Outcome { Launch, AnyKey, Launcher, Timeout };

struct Result {
    Outcome outcome = Outcome::Timeout;
    int app = -1;   // Launch: index booted
    long at = -1;   // ms of the action, or of the timeout
    int actions = 0;
    bool autoBoot = false; // Timeout: launcherBootCurrentApp() would reboot into the current app
    int savedAfter = -1;   // latch content one second after leaving the boot screen
};

struct KeyState {
    bool pressed = false;
    bool enter = false;
    std::vector<char> word;
    void clear() {
        pressed = enter = false;
        word.clear();
    }
};

class BootScreenModel {
public:
    explicit BootScreenModel(const Scenario &s) : s_(s) {}

    Result run() {
        Result r;
        const long deadline = s_.screenStart + (1000 + s_.bootToApp * s_.bootTimer * 1000);
        if (s_.latch) latch_.arm(s_.apps); // before the input task starts
        long nextPoll = s_.taskStart;
        long frame = s_.screenStart;
        long read = -1000000; // none yet
        bool onScreen = true;
        long leftAt = -1;
        for (long t = s_.taskStart - 100; t < deadline + 3000; ++t) {
            if (!onScreen && t > leftAt + 1000) break;
            for (int turn = 0; turn < 2; ++turn) {
                const bool taskTurn = (turn == 0) == s_.taskFirst;
                if (taskTurn) {
                    if (t >= s_.taskStart && t == nextPoll) {
                        poll(t);
                        nextPoll = t + 10;
                    }
                    continue;
                }
                if (!onScreen) continue;
                if (t == frame) {
                    if (!(t < deadline)) { // while condition, main.cpp:370
                        r.outcome = Outcome::Timeout;
                        r.at = t;
                        r.autoBoot = s_.bootToApp && s_.apps > 0; // launcherBootCurrentApp()
                        onScreen = false;
                    } else {
                        read = t + s_.work + 50;
                    }
                } else if (t == read) {
                    if (frameRead(t, r)) onScreen = false;
                    else frame = t + 10;
                }
                if (!onScreen) {
                    leftAt = t;
                    if (s_.latch) latch_.arm(0); // Launcher: label
                }
            }
        }
        r.savedAfter = latch_.take(false, {});
        return r;
    }

private:
    // taskInputHandler, without the e-paper branch.
    void poll(long t) {
        if (anyKeyPress_ && !(t - timer_ > 75)) return;
        if (s_.latch) latch_.save(keyStroke_.enter, keyStroke_.word); // the change
        anyKeyPress_ = false; // resetGlobals()
        selPress_ = false;
        keyStroke_.clear();
        if (s_.keypad == Keypad::Fifo) pollFifo(t);
        else pollMatrix(t);
        timer_ = t;
    }

    void pollFifo(long t) {
        bool keyPulse = false;
        KeyState pending;
        for (const Press &p : s_.presses) {
            // Each press is two chip events, both drained by the first poll at or after them.
            if (p.at <= t && p.at > lastDrain_) {
                anyKeyPress_ = true;
                if (p.key == '\n') {
                    sel_ = true;
                    pending.enter = true;
                    pending.word.push_back(0x28); // KEY_ENTER
                } else {
                    pending.word.push_back(p.key);
                }
                keyPulse = true;
            }
            const long up = p.at + p.hold;
            if (up <= t && up > lastDrain_) {
                anyKeyPress_ = true;
                keyStroke_.clear();
                if (p.key == '\n') sel_ = false;
            }
        }
        lastDrain_ = t;
        if (keyPulse) {
            pending.pressed = true;
            keyStroke_ = pending;
            anyKeyPress_ = true;
        } else {
            keyStroke_.clear();
        }
        if (sel_) selPress_ = true; // LongPress is set on the boot screen
    }

    void pollMatrix(long t) {
        KeyState k;
        for (const Press &p : s_.presses) {
            if (p.at <= t && t < p.at + p.hold) {
                if (p.key == '\n') {
                    k.enter = true;
                    k.word.push_back(0x28);
                    selPress_ = true;
                } else {
                    k.word.push_back(p.key);
                }
            }
        }
        if (k.word.empty()) {
            keyStroke_.clear();
            return;
        }
        anyKeyPress_ = true;
        k.pressed = true;
        keyStroke_ = k;
    }

    // One boot screen frame after initDisplay(): true when the boot screen is left.
    bool frameRead(long t, Result &r) {
        if (selPress_) { // check(SelPress)
            selPress_ = false;
            anyKeyPress_ = false;
            act(r, Outcome::Launcher, -1, t);
            return true;
        }
        KeyState key = keyStroke_; // _getKeyPress(), under the input lock with take()
        keyStroke_.clear();
        int appIndex = s_.latch ? latch_.take(key.enter, key.word) : launcherBootShortcutIndex(key.enter, key.word);
        const bool anyKeyTriggered = appIndex >= 0 || (key.pressed && !key.enter);
        if (!anyKeyTriggered) return false;
        if (appIndex >= 0 && appIndex < s_.apps) {
            act(r, Outcome::Launch, appIndex, t); // launcherBootAppByLabel(); fails or reboots
        } else {
            act(r, Outcome::AnyKey, -1, t); // launcherBootInstalledAppOrShowMenu()
        }
        return true; // goto Launcher, or a reboot
    }

    static void act(Result &r, Outcome o, int app, long t) {
        ++r.actions;
        r.outcome = o;
        r.app = app;
        r.at = t;
    }

    Scenario s_;
    LauncherBootShortcutLatch latch_;
    KeyState keyStroke_;
    bool anyKeyPress_ = false;
    bool selPress_ = false;
    bool sel_ = false;
    long timer_ = 0;
    long lastDrain_ = -1000000;
};

static Result run(const Scenario &s) { return BootScreenModel(s).run(); }

static std::string describe(const Scenario &s, const Result &r) {
    char buf[256];
    std::snprintf(
        buf,
        sizeof buf,
        "[keypad=%s latch=%d taskFirst=%d work=%ld press=%ld hold=%ld -> outcome=%d app=%d at=%ld actions=%d]",
        s.keypad == Keypad::Fifo ? "fifo" : "matrix",
        s.latch,
        s.taskFirst,
        s.work,
        s.presses.empty() ? -1 : s.presses[0].at,
        s.presses.empty() ? -1 : s.presses[0].hold,
        static_cast<int>(r.outcome),
        r.app,
        r.at,
        r.actions
    );
    return buf;
}

static long firstRead(const Scenario &s) { return s.screenStart + s.work + 50; }

// A digit pressed while the boot screen starts (the input task is running but the first frame
// has not read the keyboard yet) boots its app at the first read.
static void test_early_press_boots_at_first_frame() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (long at : {-40L, 0L, 1L, 30L, 60L, 100L, 149L, 200L}) {
            if (keypad == Keypad::Matrix && at < 0) continue; // not read before the task starts
            for (bool taskFirst : {true, false}) {
                Scenario s;
                s.keypad = keypad;
                s.taskFirst = taskFirst;
                s.presses = {{at, '1', 40}};
                Result r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 0, describe(s, r));
                CHECK_CTX(r.at == firstRead(s), describe(s, r));
                CHECK_CTX(r.actions == 1, describe(s, r));
            }
        }
    }
}

// 3.1.0 loses the same early press: the keystroke is cleared before the first frame reads it.
static void test_early_press_was_lost_in_310() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        Scenario s;
        s.keypad = keypad;
        s.latch = false;
        s.presses = {{1, '1', 40}};
        Result r = run(s);
        CHECK_CTX(r.outcome == Outcome::Timeout && r.autoBoot, describe(s, r));
    }
}

// A tap of any length, at every phase of a frame, boots its app exactly once, within a frame
// and a poll; 3.1.0 misses some once a frame lasts longer than a keystroke survives (~80 ms).
static void test_press_between_frames_every_phase() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (long work : {0L, 10L, 17L, 20L, 40L, 77L, 90L, 140L, 240L, 440L}) {
            const long period = work + 60;
            for (long hold : {15L, 40L, 120L, 400L}) {
                long misses310 = 0, taps = 0;
                for (bool taskFirst : {true, false}) {
                    for (long phase = 0; phase < period; ++phase) {
                        Scenario s;
                        s.keypad = keypad;
                        s.taskFirst = taskFirst;
                        s.work = work;
                        s.presses = {{s.screenStart + 2 * period + phase, '2', hold}};
                        Result r = run(s);
                        const long at = s.presses[0].at;
                        CHECK_CTX(r.outcome == Outcome::Launch && r.app == 1, describe(s, r));
                        CHECK_CTX(r.actions == 1, describe(s, r));
                        CHECK_CTX(r.at >= at && r.at <= at + period + 10, describe(s, r));

                        Scenario old = s;
                        old.latch = false;
                        Result o = run(old);
                        ++taps;
                        if (o.outcome == Outcome::Timeout) ++misses310;
                        else {
                            // Whatever 3.1.0 did, the change does too, no later.
                            CHECK_CTX(o.outcome == r.outcome && o.app == r.app, describe(old, o));
                            CHECK_CTX(r.at <= o.at, describe(old, o));
                        }
                    }
                }
                if (keypad == Keypad::Fifo && hold < 80 && period > 90) {
                    // The model reproduces the reported misses: about (T - 80) / T of the taps.
                    const double expected = (period - 80.0) / period;
                    const double seen = double(misses310) / taps;
                    CHECK_CTX(
                        seen > expected - 0.1 && seen < expected + 0.1,
                        "period=" + std::to_string(period) + " seen=" + std::to_string(seen)
                    );
                }
                if (period <= 70) CHECK_CTX(misses310 == 0, "period=" + std::to_string(period));
            }
        }
    }
}

// Holding a digit boots its app once; after the boot screen is left (a failed launch returns to
// the Launcher) the held key is not saved again.
static void test_held_press_boots_once() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (bool taskFirst : {true, false}) {
            for (long phase : {0L, 13L, 37L, 61L, 79L}) {
                Scenario s;
                s.keypad = keypad;
                s.taskFirst = taskFirst;
                s.presses = {{s.screenStart + 300 + phase, '3', 3000}};
                Result r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 2 && r.actions == 1, describe(s, r));
                CHECK_CTX(r.savedAfter == -1, describe(s, r));
            }
        }
    }
}

// Repeated taps of a digit within a frame boot once; of two digits, the first one counts.
static void test_repeated_presses_boot_once() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (long work : {20L, 140L}) {
            for (bool taskFirst : {true, false}) {
                Scenario s;
                s.keypad = keypad;
                s.taskFirst = taskFirst;
                s.work = work;
                const long base = firstRead(s) + 11; // just after a read
                s.presses = {{base, '1', 20}, {base + 30, '1', 20}, {base + 60, '1', 20}};
                Result r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 0 && r.actions == 1, describe(s, r));

                s.presses = {{base, '1', 20}, {base + 30, '3', 20}};
                r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 0 && r.actions == 1, describe(s, r));

                // The second digit is still unread when a frame takes the kept first one.
                s.presses = {{base, '1', 20}, {base + 100, '3', 20}};
                r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 0 && r.actions == 1, describe(s, r));
            }
        }
    }
}

// With no key, the boot screen still lasts 1 s + bootTimer s (only 1 s without boot-to-app),
// ending at the first frame past it, and then boots the current app if one is installed.
static void test_timeout_without_press() {
    for (bool latch : {true, false}) {
        for (int bootTimer : {0, 1, 4, 9}) {
            for (bool bootToApp : {true, false}) {
                for (int apps : {0, 1, 3}) {
                    for (long work : {20L, 140L}) {
                        Scenario s;
                        s.latch = latch;
                        s.bootTimer = bootTimer;
                        s.bootToApp = bootToApp;
                        s.apps = apps;
                        s.work = work;
                        Result r = run(s);
                        const long deadline = s.screenStart + 1000 + bootToApp * bootTimer * 1000;
                        CHECK_CTX(r.outcome == Outcome::Timeout && r.actions == 0, describe(s, r));
                        CHECK_CTX(r.at >= deadline && r.at < deadline + work + 60, describe(s, r));
                        CHECK_CTX(r.autoBoot == (bootToApp && apps > 0), describe(s, r));
                        CHECK_CTX(r.savedAfter == -1, describe(s, r));
                    }
                }
            }
        }
    }
}

// A key that is not a shortcut of an installed app is never saved: when a frame reads it, it
// opens the boot menu as before (any key), when no frame does, nothing happens, as before; and it
// does not stop a later shortcut from being saved.
static void test_invalid_keys() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (char key : {'4', '9', '0', 'a', '`'}) {
            for (bool latch : {true, false}) {
                Scenario s;
                s.keypad = keypad;
                s.latch = latch;
                s.work = 140; // 200 ms frames
                // Right after a read: no frame reads it before it is cleared.
                const long missed = firstRead(s) + 11;
                s.presses = {{missed, key, 15}};
                Result r = run(s);
                CHECK_CTX(r.outcome == Outcome::Timeout && r.actions == 0, describe(s, r));

                // Shortly before a read: read live, the any-key path.
                s.presses = {{firstRead(s) - 15, key, 15}};
                r = run(s);
                CHECK_CTX(r.outcome == Outcome::AnyKey && r.actions == 1, describe(s, r));

                // An unread invalid key, then a valid one: the valid one boots.
                if (!latch) continue;
                s.presses = {{missed, key, 15}, {missed + 100, '2', 15}};
                r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 1, describe(s, r));
            }
        }
    }
}

// Enter held at a frame still enters the Launcher, ahead of a digit saved before it, and the saved
// digit is dropped there: it never reaches the menu's own key bindings.
static void test_enter_wins_and_drops_a_saved_digit() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (bool taskFirst : {true, false}) {
            Scenario s;
            s.keypad = keypad;
            s.taskFirst = taskFirst;
            s.work = 140;
            const long base = firstRead(s) + 11;
            s.presses = {{base, '1', 15}, {base + 120, '\n', 150}, {base + 400, '2', 15}};
            Result r = run(s);
            CHECK_CTX(r.outcome == Outcome::Launcher && r.actions == 1, describe(s, r));
            CHECK_CTX(r.savedAfter == -1, describe(s, r));
        }
    }
}

// A quick Enter tap that no frame sees as held (on the fifo keypad, its press and release are
// drained together) drops a digit saved before it, so neither acts, as in 3.1.0, where both were
// lost. A digit after it still boots. The matrix keypad never reports a tap that falls in the
// input task's 75 ms skip, so there the kept digit boots.
static void test_quick_enter_drops_a_saved_digit() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        for (bool taskFirst : {true, false}) {
            for (long gap : {20L, 30L, 60L}) {
                Scenario s;
                s.keypad = keypad;
                s.taskFirst = taskFirst;
                s.work = 140;
                const long base = firstRead(s) + 11;
                s.presses = {{base, '1', 15}, {base + gap, '\n', 15}};
                Result r = run(s);
                if (keypad == Keypad::Matrix) {
                    CHECK_CTX(r.outcome == Outcome::Launch && r.app == 0, describe(s, r));
                    continue;
                }
                CHECK_CTX(r.outcome == Outcome::Timeout && r.actions == 0, describe(s, r));
                Scenario old = s;
                old.latch = false;
                Result o = run(old);
                CHECK_CTX(o.outcome == Outcome::Timeout && o.actions == 0, describe(old, o));

                s.presses.push_back({base + 300, '2', 15});
                r = run(s);
                CHECK_CTX(r.outcome == Outcome::Launch && r.app == 1, describe(s, r));
            }
        }
    }
}

// With no app installed digits are ordinary keys, as before.
static void test_no_apps_installed() {
    for (Keypad keypad : {Keypad::Fifo, Keypad::Matrix}) {
        Scenario s;
        s.keypad = keypad;
        s.apps = 0;
        s.work = 140;
        s.presses = {{firstRead(s) + 11, '1', 15}};
        Result r = run(s);
        CHECK_CTX(r.outcome == Outcome::Timeout && !r.autoBoot && r.actions == 0, describe(s, r));
        s.presses = {{firstRead(s) - 15, '1', 15}};
        r = run(s);
        CHECK_CTX(r.outcome == Outcome::AnyKey && r.actions == 1, describe(s, r));
    }
}

int main() {
    struct {
        const char *name;
        void (*fn)();
    } tests[] = {
        {"index_maps_digits_to_apps",            test_index_maps_digits_to_apps         },
        {"index_matches_310_for_every_key",      test_index_matches_310_for_every_key   },
        {"latch_is_off_until_armed",             test_latch_is_off_until_armed          },
        {"latch_keeps_only_installed_apps",      test_latch_keeps_only_installed_apps   },
        {"latch_gives_a_key_once",               test_latch_gives_a_key_once            },
        {"latch_keeps_the_first_key",            test_latch_keeps_the_first_key         },
        {"invalid_key_does_not_block_a_valid_one", test_invalid_key_does_not_block_a_valid_one},
        {"disarming_drops_a_saved_key",          test_disarming_drops_a_saved_key       },
        {"take_falls_back_to_the_live_key",      test_take_falls_back_to_the_live_key   },
        {"enter_drops_a_saved_key",              test_enter_drops_a_saved_key           },
        {"rearming_drops_a_saved_key",           test_rearming_drops_a_saved_key        },
        {"early_press_boots_at_first_frame",     test_early_press_boots_at_first_frame  },
        {"early_press_was_lost_in_310",          test_early_press_was_lost_in_310       },
        {"press_between_frames_every_phase",     test_press_between_frames_every_phase  },
        {"held_press_boots_once",                test_held_press_boots_once             },
        {"repeated_presses_boot_once",           test_repeated_presses_boot_once        },
        {"timeout_without_press",                test_timeout_without_press             },
        {"invalid_keys",                         test_invalid_keys                      },
        {"enter_wins_and_drops_a_saved_digit",   test_enter_wins_and_drops_a_saved_digit},
        {"quick_enter_drops_a_saved_digit",      test_quick_enter_drops_a_saved_digit   },
        {"no_apps_installed",                    test_no_apps_installed                 },
    };
    int failedTests = 0;
    for (auto &t : tests) {
        const int before = g_failures;
        t.fn();
        const bool ok = g_failures == before;
        if (!ok) ++failedTests;
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", t.name);
    }
    std::printf("%d checks, %d failed, %d of %zu tests failed\n", g_checks, g_failures, failedTests, std::size(tests));
    return failedTests ? 1 : 0;
}
