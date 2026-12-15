// Managed fixed-slot lifecycle: which choices the owner's menu offers, as plain data. The menu
// (lc_menu.cpp) only draws these; the rules live here, where the host tests reach them.
#ifndef LAUNCHER_LC_CHOICES_H
#define LAUNCHER_LC_CHOICES_H

#include "lc_engine.h"
#include "lc_record.h"
#include <vector>

namespace lc {

struct SwitchOption {
    Choice choice;
    uint32_t gen; // Choice::Restore: 0 for the app's latest kept copy, else that copy
    char label[40];
};

// Switching the slot to `app`: "latest" only when the record marks one; every other saved copy
// by its number as its files are named (8 hex digits); keep only when the data is already that
// app's; a fresh start always. `copies` are the numbers on the card (not verified here: the
// engine verifies the one chosen).
std::vector<SwitchOption>
switchOptions(const Record &r, const char *app, const std::vector<uint32_t> &copies);

enum class PendingAction : uint8_t { Resume, Abort, OtherCopy, Fresh, Discard, Leave };

// The recovery screen. Abort only before anything was overwritten (Leaving, Captured). Choices
// that give up the pinned copy (another copy, a fresh start) only once the slot is being written
// and the card is present (a pulled card is not a lost copy), and never for a Keep switch, whose
// live data has no copy. Discard (the slot becomes free; data with an owner keeps it, the
// outgoing data of a Fresh or Restore switch is already saved) for a target that can't be
// finished.
std::vector<PendingAction> pendingActions(const Record &r, bool cardPresent);

// One line of the prune screens: "<app> <8 hex> <size>" plus what happened to it.
struct PruneLine {
    char label[80];
};

// The prune confirmation: "Cancel" first (selected by default), then "Remove N copies, <size>",
// then one line per item. Only the "Remove" line confirms: Cancel, Esc (-1), a line of the list
// or anything else removes nothing.
constexpr int kPruneRemoveLine = 1;
std::vector<PruneLine> pruneConfirmLines(const std::vector<PrunePlan> &plans);
inline bool pruneConfirmed(int picked) { return picked == kPruneRemoveLine; }

// After a prune: one line per confirmed item still on the card (or not known to be gone), saying
// why; `removed` and `freed` count the items that went.
std::vector<PruneLine>
pruneOutcomeLines(const std::vector<PrunePlan> &plans, size_t &removed, uint64_t &freed);

// "512 B", "12 KB", "1.5 MB" (1024-based, rounded up to the unit shown).
void sizeText(uint64_t bytes, char *out, size_t cap);

} // namespace lc

#endif
