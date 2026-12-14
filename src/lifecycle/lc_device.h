// Managed fixed-slot lifecycle: device glue between the engine and Launcher.
#ifndef LAUNCHER_LC_DEVICE_H
#define LAUNCHER_LC_DEVICE_H

#if defined(LAUNCHER_LIFECYCLE)
#include "lc_engine.h"

namespace lc {
uint32_t session();
LayoutState deviceLayout(ManagedLayout &out);
// The engine on the device's ports, or nullptr when the layout isn't managed. The caller
// reloads it (load()) before each decision.
Engine *deviceEngine();
// Records that the NimBLE bonds now in the store are `app`'s own (an adopted app keeps them).
bool bondsOwnedBy(const char *app);
Storage &deviceStorage();
Hasher &deviceHasher();
// Re-reads the table and the record and rebuilds the fence.
void refreshFence();
} // namespace lc

// The owner's menu for managed slots; with an operation pending it is the recovery screen.
void lcShowMenu();
// A managed or blocked layout: the menu has something to show.
bool lcMenuAvailable();
// At boot: an operation pending, setup needed or the record unusable. The owner decides
// before anything auto-launches.
bool lcBootNeedsOwner();

#else

inline void lcShowMenu() {}
inline bool lcMenuAvailable() { return false; }
inline bool lcBootNeedsOwner() { return false; }

#endif

#endif
