// Manifest strictness: the shared corpus in manifest-corpus/ (see its README.md) through the device's
// own loader, and the rules it pins. A manifest is refused unless it is exactly one RFC 8259 JSON
// object in valid UTF-8, with no NUL, no unpaired surrogate and no repeated key: a lenient read of
// anything else could differ from what a strict host checker approved.
#include <dirent.h>
#include <fstream>
#include <set>
#include <sstream>

// The digest of manifest-corpus/SHA256SUMS. Another copy of the corpus is the same when its pin is
// equal; no test compares the two, so compare them whenever either changes (see the README there).
static const std::string kManifestCorpusSums =
    "c8703e1f1646e408b399c244ff54b1cde5ae84cd7b82d8e4ad866a8a202868a8";

static std::string corpusPath(const std::string &name) {
    std::string self = __FILE__; // run.sh compiles this file by its absolute path
    return self.substr(0, self.rfind('/') + 1) + "manifest-corpus/" + name;
}

static bool readCorpusFile(const std::string &name, std::string &out) {
    std::ifstream f(corpusPath(name), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

static std::string digestOf(const std::string &bytes) {
    return hex(sha(std::vector<uint8_t>(bytes.begin(), bytes.end())));
}

static std::vector<std::string> splitOn(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t at = 0;
    for (size_t next; (next = s.find(sep, at)) != std::string::npos; at = next + 1)
        out.push_back(s.substr(at, next - at));
    out.push_back(s.substr(at));
    return out;
}

static std::string hexOf(const char *s) {
    static const char *h = "0123456789abcdef";
    std::string out;
    for (; *s; ++s) {
        out += h[uint8_t(*s) >> 4];
        out += h[uint8_t(*s) & 15];
    }
    return out;
}

static Region managedDataRegion() {
    const Policy &p = cardputerAdvPolicy();
    for (size_t i = 0; i < p.count; ++i)
        if (p.regions[i].role == Role::ManagedData) return p.regions[i];
    throw "no managed data region";
}

static void test_the_manifest_corpus_is_intact() {
    std::string sums;
    CHECK(readCorpusFile("SHA256SUMS", sums));
    CHECK(digestOf(sums) == kManifestCorpusSums);
    std::set<std::string> listed{"SHA256SUMS"};
    for (const std::string &line : splitOn(sums, '\n')) {
        if (line.empty()) continue;
        CHECK(line.size() > 66 && line.compare(64, 2, "  ") == 0);
        std::string name = line.substr(66), bytes;
        CHECK(readCorpusFile(name, bytes));
        if (digestOf(bytes) != line.substr(0, 64))
            std::fprintf(stderr, "  corpus file changed: %s\n", name.c_str());
        CHECK(digestOf(bytes) == line.substr(0, 64));
        listed.insert(name);
    }
    // Every file in the directory is listed, so nothing in it goes unchecked.
    std::set<std::string> present;
    DIR *d = opendir(corpusPath("").c_str());
    CHECK(d != nullptr);
    for (dirent *e; d && (e = readdir(d));)
        if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) present.insert(e->d_name);
    if (d) closedir(d);
    CHECK(present == listed);
}

static void test_the_manifest_loader_gives_every_corpus_verdict() {
    std::string table;
    CHECK(readCorpusFile("cases.tsv", table));
    const Region data = managedDataRegion();
    size_t cases = 0, refused = 0, admitted_ = 0;
    std::set<std::string> seen;
    for (const std::string &line : splitOn(table, '\n')) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f = splitOn(line, '\t');
        CHECK_EQ(f.size(), size_t(5));
        if (f.size() != 5) continue;
        const std::string &file = f[0], &dir = f[1], &verdict = f[2], &name = f[3];
        CHECK(seen.insert(file).second);
        CHECK(verdict == "admit" || verdict == "load" || verdict == "refuse");
        std::string bytes;
        CHECK(readCorpusFile(file, bytes));
        FakeSd sd;
        sd.files["/lc/pkg/" + dir + "/manifest.json"] = std::vector<uint8_t>(bytes.begin(), bytes.end());
        Sha256 hasher;
        Library lib(sd, hasher);
        Manifest m;
        const Status s = lib.loadManifest(dir.c_str(), m);
        const bool loads = s == Status::Ok;
        const bool admits = loads && admitted(m) && dataShapeMatches(m, data);
        const char *got = !loads ? "refuse" : admits ? "admit" : "load";
        if (verdict != got)
            std::fprintf(stderr, "  %s: %s, expected %s\n", file.c_str(), got, verdict.c_str());
        CHECK(verdict == got);
        if (loads) CHECK(hexOf(m.name) == name);
        ++cases;
        refused += !loads;
        admitted_ += admits;
    }
    // Every case file is in the table (the corpus's own files aside).
    std::string sums;
    CHECK(readCorpusFile("SHA256SUMS", sums));
    for (const std::string &line : splitOn(sums, '\n')) {
        if (line.size() <= 66) continue;
        const std::string name = line.substr(66);
        const bool own = name == "README.md" || name == "cases.tsv" || name == ".gitattributes";
        if (!own) CHECK(seen.count(name) == 1);
    }
    CHECK(cases >= 128 && refused >= 100 && admitted_ >= 16);
}

// What the corpus can't show by itself: the refusals are parseManifest's own, not the loader's.
static void test_parse_manifest_refuses_ambiguous_text_itself() {
    World w;
    Manifest m;
    const std::string j = manifestJson(w.pkgs["alpha"]);
    auto parses = [&](const std::string &text) {
        return parseManifest(text.data(), text.size(), "alpha", m) == Status::Ok;
    };
    CHECK(parses(j));
    CHECK(parses(" \t\r\n" + j + "\r\n"));
    CHECK(!parses(j + "x"));
    CHECK(!parses(j + std::string(1, '\0')));                   // the length counts, not the NUL
    CHECK(!parses(j.substr(0, j.size() - 1)));                  // cut before its last brace
    std::string dup = j;
    dup.insert(dup.find("\"fs_only\""), "\"fs_only\":false,"); // the last copy would admit
    CHECK(!parses(dup));
    std::string nul = j;
    nul.insert(nul.find("\"nvs_state\""), "\"nvs_state\\u0000\":true,");
    CHECK(!parses(nul));
    std::string deep = j;
    deep.replace(deep.find("\"1.0\""), 5, std::string(40, '[') + std::string(40, ']'));
    CHECK(!parses(deep)); // too deep for the scan as for ArduinoJson; refused either way
}

// Bounded work whoever the caller is: the length is checked before anything is read, and the scan
// keeps no stack of its own (one bit per level, 32 levels), so neither size nor nesting can make it
// recurse or overrun.
static void test_parse_manifest_bounds_its_input() {
    World w;
    Manifest m;
    const std::string j = manifestJson(w.pkgs["alpha"]);
    auto parses = [&](const std::string &text) {
        return parseManifest(text.data(), text.size(), "alpha", m) == Status::Ok;
    };
    CHECK(j.size() < kManifestMax);
    CHECK(parses(j + std::string(kManifestMax - j.size(), ' ')));      // exactly kManifestMax bytes
    CHECK(!parses(j + std::string(kManifestMax - j.size() + 1, ' '))); // one more
    // A long text is refused unread: the scan would accept it, so only the length check refuses it.
    CHECK(!parses(j + std::string(64 * 1024, ' ')));
    // Nesting at and past the scan's 32 levels, and as deep as the length allows (an overrun of the
    // level bits is undefined behaviour, which the sanitizers abort on).
    const size_t deepest = (kManifestMax - (j.size() - 5)) / 2; // as deep as kManifestMax bytes allow
    CHECK(deepest > 200);
    for (size_t levels : {size_t(31), size_t(32), size_t(33), size_t(64), deepest}) {
        std::string deep = j;
        deep.replace(deep.find("\"1.0\""), 5, std::string(levels, '[') + std::string(levels, ']'));
        CHECK(deep.size() <= kManifestMax);
        CHECK(!parses(deep));
    }
    // A buffer that ends inside a string (a UTF-8 sequence, an escape), a literal or a number, with no
    // NUL after it (the loader always adds one; another caller need not): refused without reading past
    // its end, which ASan checks because each buffer is exactly its text.
    const char *const tails[] = {
        "\"A\xe2", "\"A\xe2\x82", "\"A\xf0\x9f\x98", "\"A\\", "\"A\\u00e", "\"A\\ud83d", "\"A\\ud83d\\ude0",
        "t",       "tr",          "tru",             "f",     "fals",      "n",          "nul",
        "-",       "1.",          "1e",              "1e+",   "12",        "0",          "-0.5E"};
    for (const char *tail : tails) {
        const std::string t = std::string("{\"name\":") + tail;
        const std::vector<char> exact(t.begin(), t.end());
        CHECK(parseManifest(exact.data(), exact.size(), "alpha", m) != Status::Ok);
    }
    // A closer with no container open: refused before the level count could go below zero (undefined
    // behaviour the sanitizers abort on).
    for (const char *text : {"]", "],", "]x", "] {}", "]]", "}", "},", "{}]", "{}],"}) CHECK(!parses(text));
}

// The scan's rules by themselves. ArduinoJson 7.4.3 refuses much of this text too, so through
// parseManifest a weakened rule would not show (and an ArduinoJson upgrade could then let it through);
// here each must hold on its own. Every buffer is exactly its text, so a read past it is an ASan report.
static void test_the_manifest_scan_is_strict_by_itself() {
    auto scan = [](const std::string &text) {
        const std::vector<char> exact(text.begin(), text.end());
        return strictObjectKeys(exact.data(), exact.size());
    };
    // Accepted, counting the keys of every object at every level.
    CHECK(scan("{}") == 0);
    CHECK(scan(" \t\r\n{\"a\":1}\r\n") == 1);
    CHECK(scan("{\"a\":[1,2],\"b\":{}}") == 2);               // an array is not an object
    CHECK(scan("{\"a\":{},\"b\":[1,{\"c\":[]}]}") == 3);      // a level reused by the other kind
    CHECK(scan("{\"a\":[{\"b\":true},{\"c\":false}],\"d\":null}") == 4);
    CHECK(scan("{\"a\":[-0,0.5,-1.25e+3,2E-2,10]}") == 1);
    CHECK(scan("{\"a\":\"\\\"\\\\\\/\\b\\f\\n\\r\\t\\u00e9\\ud83d\\ude00\"}") == 1);
    CHECK(scan("{\"a\":1,\"a\":2}") == 2); // a repeat is counted; parseManifest refuses the count
    // Refused, a rule of the scan's own on each line.
    const char *const refused[] = {
        "", " ", "[]", "[{}]", "\"a\"", "1", "true", "null",                        // not one object
        "{", "{\"a\"", "{\"a\":", "{\"a\":1", "{\"a\":[1", "{\"a\":\"b",              // cut short
        "{\"a\" 1}", "{\"a\"::1}", "{1:1}", "{a:1}", "{'a':1}",                       // keys, colons
        "{\"a\":1,}", "{,\"a\":1}", "{\"a\":1,,\"b\":2}", "{\"a\":1 \"b\":2}",        // object commas
        "{\"a\":[1,]}", "{\"a\":[,1]}", "{\"a\":[1 2]}", "{\"a\":[\"b\":1]}",         // array commas
        "{\"a\":[1}}", "{\"a\":{\"b\":1]}", "{\"a\":[{}}]}", "{\"a\":{},\"b\":[1,2}}", // closers
        "{\"a\":1.}", "{\"a\":.5}", "{\"a\":1e}", "{\"a\":1E+}", "{\"a\":+1}",       // numbers
        "{\"a\":01}", "{\"a\":-}", "{\"a\":-01}", "{\"a\":0x1}",
        "{\"a\":tru}", "{\"a\":True}", "{\"a\":nul}", "{\"a\":NaN}",                // literals
        "{\"a\":\"\\x\"}", "{\"a\":\"\\u00G0\"}", "{\"a\":\"\\'\"}",                // escapes
        "{\"a\":1}x", "{\"a\":1}{}", "{\"a\":1}\f", "\f{\"a\":1}", "\v{}",            // around it
    };
    for (const char *text : refused) CHECK(scan(text) == -1);
    // A backslash then a NUL: the NUL is not an escape character (nor allowed raw).
    CHECK(scan(std::string("{\"a\":\"\\") + '\0' + "\"}") == -1);
}

#define LC_MANIFEST_TESTS                                                                                    \
    T(test_the_manifest_corpus_is_intact), T(test_the_manifest_loader_gives_every_corpus_verdict),           \
        T(test_parse_manifest_refuses_ambiguous_text_itself), T(test_parse_manifest_bounds_its_input),       \
        T(test_the_manifest_scan_is_strict_by_itself),
