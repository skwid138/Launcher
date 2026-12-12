// Host tests for src/ble_bonds.cpp, compiled unmodified against an in-memory
// NVS (fakes/). The live NimBLE namespace is "nimble_bond"; the running
// firmware writes its records there.
#include "ble_bonds.h"
#include "fake_nvs.h"
#include <cstdio>
#include <functional>

namespace {
int g_failures = 0;
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "  %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);                         \
            ++g_failures;                                                                                    \
        }                                                                                                    \
    } while (0)

const char *kLive = "nimble_bond";

// The app labelled `label` boots and pairs: Launcher hands it the store, then
// it writes a record.
void runAndPair(const char *label, const std::string &record) {
    CHECK(launcherBleBondsSwitchTo(label));
    fake::putBlob(kLive, "our_sec_1", record);
}
std::string live() {
    auto &m = fake::ns(kLive);
    auto it = m.find("our_sec_1");
    std::string out = it == m.end() ? "" : it->second;
    return m.size() > 1 ? "+" + out : out; // never more than the one record these tests write
}

void test_launching_another_app_stashes_its_bonds_and_restores_them() {
    fake::table({"alpha0", "beta00"});
    runAndPair("alpha0", "A");
    runAndPair("beta00", "B");
    CHECK(launcherBleBondsSwitchTo("alpha0"));
    CHECK(live() == "A");
    CHECK(launcherBleBondsSwitchTo("beta00"));
    CHECK(live() == "B");
}

void test_an_update_keeps_the_apps_own_bonds() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    CHECK(launcherBleBondsSwitchTo("alpha0")); // an update keeps the label
    CHECK(live() == "A");
}

// Install labels are the name's first six letters and digits, so a deleted
// app's label comes back with the next install of a similar name. A switch
// checks the owner against the table the install has just written, finds the
// label again, and keeps the deleted firmware's records.
void test_a_switch_alone_hands_a_deleted_apps_bonds_to_a_reused_label() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    fake::table({});         // deleted: no bond call on that path
    fake::table({"alpha0"}); // another firmware installed under the same label
    CHECK(launcherBleBondsSwitchTo("alpha0"));
    CHECK(live() == "A");
}

void test_a_new_install_under_a_deleted_apps_label_starts_without_its_live_bonds() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    fake::table({});
    fake::table({"alpha0"});
    CHECK(launcherBleBondsSwitchToNewInstall("alpha0"));
    CHECK(live() == "");
    CHECK(launcherBleBondsCount() == 0);
}

void test_a_new_install_under_a_deleted_apps_label_never_gets_its_stash() {
    fake::table({"alpha0", "beta00"});
    runAndPair("alpha0", "A");
    runAndPair("beta00", "B"); // alpha0's records are in the stash now
    fake::table({"beta00"});
    fake::table({"beta00", "alpha0"});
    CHECK(launcherBleBondsSwitchToNewInstall("alpha0"));
    CHECK(live() == "");
    CHECK(launcherBleBondsSwitchTo("beta00"));
    CHECK(live() == "B"); // the other app keeps its bonds
    CHECK(launcherBleBondsSwitchTo("alpha0"));
    CHECK(live() == "");
}

void test_a_new_install_under_a_new_label_keeps_every_other_apps_bonds() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    fake::table({"alpha0", "gamma0"});
    CHECK(launcherBleBondsSwitchToNewInstall("gamma0"));
    CHECK(live() == "");
    CHECK(launcherBleBondsSwitchTo("alpha0"));
    CHECK(live() == "A");
}

void test_forget_drops_only_that_labels_records() {
    fake::table({"alpha0", "beta00"});
    runAndPair("alpha0", "A");
    runAndPair("beta00", "B");
    CHECK(launcherBleBondsForget("alpha0"));
    CHECK(live() == "B");
    CHECK(launcherBleBondsSwitchTo("alpha0"));
    CHECK(live() == "");
    CHECK(launcherBleBondsSwitchTo("beta00"));
    CHECK(live() == "B");
}

void test_forget_drops_the_live_store_its_label_owns() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    CHECK(launcherBleBondsForget("alpha0"));
    CHECK(live() == "");
}

void test_forget_reports_a_refused_erase() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    fake::failEraseAll = true;
    CHECK(!launcherBleBondsForget("alpha0"));
    CHECK(live() == "A");
    fake::failEraseAll = true;
    CHECK(!launcherBleBondsSwitchToNewInstall("alpha0"));
    CHECK(launcherBleBondsSwitchToNewInstall("alpha0"));
    CHECK(live() == "");
}

void test_forget_without_a_label_does_nothing() {
    fake::table({"alpha0"});
    runAndPair("alpha0", "A");
    CHECK(!launcherBleBondsForget(""));
    CHECK(!launcherBleBondsForget(nullptr));
    CHECK(!launcherBleBondsSwitchToNewInstall(""));
    CHECK(live() == "A");
}

void test_forget_on_a_device_that_never_paired_creates_no_bond_namespace() {
    fake::table({"alpha0"});
    CHECK(launcherBleBondsForget("alpha0"));
    CHECK(!fake::hasNamespace(kLive));
}

struct Test {
    const char *name;
    void (*fn)();
};
#define T(f) {#f, f}
const Test kTests[] = {
    T(test_launching_another_app_stashes_its_bonds_and_restores_them),
    T(test_an_update_keeps_the_apps_own_bonds),
    T(test_a_switch_alone_hands_a_deleted_apps_bonds_to_a_reused_label),
    T(test_a_new_install_under_a_deleted_apps_label_starts_without_its_live_bonds),
    T(test_a_new_install_under_a_deleted_apps_label_never_gets_its_stash),
    T(test_a_new_install_under_a_new_label_keeps_every_other_apps_bonds),
    T(test_forget_drops_only_that_labels_records),
    T(test_forget_drops_the_live_store_its_label_owns),
    T(test_forget_reports_a_refused_erase),
    T(test_forget_without_a_label_does_nothing),
    T(test_forget_on_a_device_that_never_paired_creates_no_bond_namespace),
};
} // namespace

int main() {
    int failed = 0;
    for (const Test &t : kTests) {
        fake::reset();
        int before = g_failures;
        t.fn();
        bool ok = g_failures == before;
        if (!ok) ++failed;
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", t.name);
    }
    std::printf("%d of %zu tests failed\n", failed, sizeof kTests / sizeof kTests[0]);
    return failed ? 1 : 0;
}
