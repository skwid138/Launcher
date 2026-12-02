#pragma once
#include "Arduino.h"
#include <vector>
struct LauncherPartitionEntry {
    uint32_t offset = 0;
    uint32_t size = 0;
    char label[17] = {0};
};
struct LauncherPartitionTable {
    std::vector<LauncherPartitionEntry> entries;
};
bool launcherPartitionReadCurrentUnchecked(LauncherPartitionTable &table, String *error = nullptr);
const LauncherPartitionEntry *
launcherPartitionFindByLabel(const LauncherPartitionTable &table, const char *label);
