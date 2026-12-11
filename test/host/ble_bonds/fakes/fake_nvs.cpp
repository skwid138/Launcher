// In-memory NVS for ble_bonds.cpp: the three C calls it makes directly and the lnvs helpers it
// uses (declared by the real nvs_helpers.h), over one store.
#include "fake_nvs.h"
#include "idf/launcher_platform.h"
#include "nvs.h"
#include "nvs_helpers.h"
#include "partition_table_model.h"
#include <cstdarg>
#include <cstdio>

namespace {
struct Item {
    nvs_type_t type;
    std::string bytes;
};
std::map<std::string, std::map<std::string, Item>> g_store;
std::vector<std::string> g_handles; // handle h names g_handles[h - 1]
std::vector<std::string> g_table;

std::map<std::string, Item> *space(nvs_handle_t h) {
    if (h == 0 || h > g_handles.size()) return nullptr;
    auto it = g_store.find(g_handles[h - 1]);
    return it == g_store.end() ? nullptr : &it->second;
}
} // namespace

namespace fake {
bool failEraseAll = false;
std::map<std::string, std::string> &ns(const std::string &name) {
    static std::map<std::string, std::string> view;
    view.clear();
    for (const auto &kv : g_store[name]) view[kv.first] = kv.second.bytes;
    return view;
}
bool hasNamespace(const std::string &name) { return g_store.count(name) != 0; }
void reset() {
    g_store.clear();
    g_handles.clear();
    g_table.clear();
    failEraseAll = false;
}
void table(const std::vector<std::string> &labels) { g_table = labels; }
void putBlob(const std::string &name, const std::string &key, const std::string &bytes) {
    g_store[name][key] = {NVS_TYPE_BLOB, bytes};
}
} // namespace fake

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value) {
    auto *s = space(h);
    if (!s) return ESP_FAIL;
    (*s)[key] = {NVS_TYPE_STR, value};
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) {
    auto *s = space(h);
    if (!s) return ESP_FAIL;
    return s->erase(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_erase_all(nvs_handle_t h) {
    auto *s = space(h);
    if (!s) return ESP_FAIL;
    if (fake::failEraseAll) {
        fake::failEraseAll = false;
        return ESP_FAIL;
    }
    s->clear();
    return ESP_OK;
}

namespace lnvs {
Handle::Handle(const char *ns, bool write) { open(ns, write); }
Handle::~Handle() {}
bool Handle::open(const char *ns, bool write) {
    handle = 0;
    if (!write && !g_store.count(ns)) return false;
    g_store[ns];
    g_handles.push_back(ns);
    handle = nvs_handle_t(g_handles.size());
    return true;
}
bool Handle::commit() { return handle != 0; }

std::vector<String> keys(const char *ns, nvs_type_t filter) {
    std::vector<String> out;
    auto it = g_store.find(ns);
    if (it == g_store.end()) return out;
    for (const auto &kv : it->second)
        if (filter == NVS_TYPE_ANY || kv.second.type == filter) out.push_back(String(kv.first.c_str()));
    return out;
}
bool exists(const char *ns) { return g_store.count(ns) && !g_store[ns].empty(); }
bool eraseNamespace(const char *ns) {
    g_store.erase(ns);
    return true;
}
String getString(nvs_handle_t h, const char *key, size_t maxLen) {
    auto *s = space(h);
    if (!s) return "";
    auto it = s->find(key);
    if (it == s->end() || it->second.type != NVS_TYPE_STR) return "";
    if (maxLen && it->second.bytes.size() > maxLen) return "";
    return String(it->second.bytes.c_str());
}
String getString(const char *ns, const char *key, size_t maxLen) {
    Handle h(ns, false);
    return h ? getString(h.raw(), key, maxLen) : String("");
}
bool setString(nvs_handle_t h, const char *key, const char *value) {
    return nvs_set_str(h, key, value) == ESP_OK;
}
bool setString(const char *ns, const char *key, const char *value) {
    Handle h(ns, true);
    return h && setString(h.raw(), key, value);
}
bool eraseKey(nvs_handle_t h, const char *key) {
    esp_err_t e = nvs_erase_key(h, key);
    return e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND;
}
bool copyBlob(nvs_handle_t from, const char *fromKey, nvs_handle_t to, const char *toKey, size_t maxLen) {
    auto *a = space(from);
    auto *b = space(to);
    if (!a || !b) return false;
    auto it = a->find(fromKey);
    if (it == a->end() || it->second.type != NVS_TYPE_BLOB || it->second.bytes.size() > maxLen) return false;
    (*b)[toKey] = it->second;
    return true;
}
} // namespace lnvs

bool launcherPartitionReadCurrent(LauncherPartitionTable &table, String *) {
    table.entries.clear();
    for (const std::string &l : g_table) {
        LauncherPartitionEntry e;
        std::snprintf(e.label, sizeof e.label, "%s", l.c_str());
        table.entries.push_back(e);
    }
    return true;
}
const LauncherPartitionEntry *
launcherPartitionFindByLabel(const LauncherPartitionTable &table, const char *label) {
    for (const LauncherPartitionEntry &e : table.entries)
        if (std::string(e.label) == label) return &e;
    return nullptr;
}
void launcherConsolePrintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
}
