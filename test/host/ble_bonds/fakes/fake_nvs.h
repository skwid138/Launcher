// Test access to the in-memory NVS and partition table behind the fakes.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace fake {
// namespace -> key -> raw bytes; blobs only, except Launcher's own string keys.
std::map<std::string, std::string> &ns(const std::string &name);
bool hasNamespace(const std::string &name);
void reset();
// The app labels in the current partition table.
void table(const std::vector<std::string> &labels);
// Writes a raw record, as a running firmware's NimBLE would.
void putBlob(const std::string &ns, const std::string &key, const std::string &bytes);
// The next nvs_erase_all fails.
extern bool failEraseAll;
} // namespace fake
