// Managed fixed-slot lifecycle: which choices the owner's menu offers, as plain data. The menu
// (lc_menu.cpp) only draws these; the rules live here, where the host tests reach them.
#ifndef LAUNCHER_LC_CHOICES_H
#define LAUNCHER_LC_CHOICES_H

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
// and the card is present: a pulled card is not a lost copy. Discard (the slot becomes free; the
// outgoing data is already saved) for a target that can't be finished.
std::vector<PendingAction> pendingActions(const Record &r, bool cardPresent);

} // namespace lc

#endif
