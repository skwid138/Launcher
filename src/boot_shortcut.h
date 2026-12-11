#ifndef LAUNCHER_BOOT_SHORTCUT_H
#define LAUNCHER_BOOT_SHORTCUT_H

#include <vector>

// App a key boots from the boot screen: 1..9 and 0 select installed apps 1..10. Returns its index
// (0..9) or -1. Only the first key counts, and never one with Enter, which opens the Launcher.
inline int launcherBootShortcutIndex(bool enter, const std::vector<char> &word) {
    if (enter || word.empty()) return -1;
    if (word[0] >= '1' && word[0] <= '9') return word[0] - '1';
    return word[0] == '0' ? 9 : -1;
}

// The boot screen reads the keyboard once per frame (60 ms or more), while the input task clears
// a keystroke nobody read after about 75 ms, so a digit tapped between two reads was lost. The
// input task saves an unread shortcut here just before clearing it, and the boot screen takes it
// once. A later Enter drops it: Enter asks for the Launcher. Used only under launcherInputLock().
struct LauncherBootShortcutLatch {
    int apps = 0;   // shortcuts kept: indexes below this; 0 keeps none
    int saved = -1; // index waiting to be taken, or -1

    // Keeps shortcuts for `appCount` installed apps from now on (0: none) and drops a saved one.
    void arm(int appCount) {
        apps = appCount;
        saved = -1;
    }
    // Keeps the first valid shortcut of an unread keystroke until it is taken.
    void save(bool enter, const std::vector<char> &word) {
        if (enter) saved = -1;
        int i = launcherBootShortcutIndex(enter, word);
        if (saved < 0 && i >= 0 && i < apps) saved = i;
    }
    // The app a boot screen frame reading the live key `enter`/`word` acts on: the saved index,
    // once, else the live key's; -1 for none.
    int take(bool enter, const std::vector<char> &word) {
        int i = saved;
        saved = -1;
        return i >= 0 && !enter ? i : launcherBootShortcutIndex(enter, word);
    }
};

#endif
