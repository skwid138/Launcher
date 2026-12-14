// Host fake of the partition table model: the current table is whatever the test sets.
#pragma once
#include "Arduino.h"
#include <vector>

struct LauncherPartitionEntry {
    char label[17] = {0};
    bool ota = true;
    bool isOtaApp() const { return ota; }
};
struct LauncherPartitionTable {
    std::vector<LauncherPartitionEntry> entries;
};
bool launcherPartitionReadCurrent(LauncherPartitionTable &table, String *error = nullptr);
const LauncherPartitionEntry *
launcherPartitionFindByLabel(const LauncherPartitionTable &table, const char *label);
