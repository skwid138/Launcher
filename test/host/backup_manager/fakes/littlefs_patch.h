#pragma once
#include "partition_table_model.h"
bool launcherPatchReducedLittlefsSuperblocks(
    uint32_t address, uint32_t size, String *error = nullptr, bool *patched = nullptr
);
