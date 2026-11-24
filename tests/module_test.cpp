// Module registration and versioned saves (0.23.4, scope item 19).
//
// The promise is that a game can enable only the systems it needs and still load a save
// written by a build with a different set. This suite holds the engine to it: a save made with
// three modules is loaded into a registry that has two of them and a newer version of one, and
// every outcome - applied, unknown, rejected - is counted and inspectable rather than silent.
//
// No GL, no framework, no display.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/module_registry.hh"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

using namespace mare::runtime;

// A system with state worth saving: a name, a number and a float.
class EconomyModule : public Module {
public:
    explicit EconomyModule(int version = 2) : version_(version) {}
    const char *name() const override { return "economy"; }
    int version() const override { return version_; }

    bool save(ByteWriter &w) const override {
        w.u32((uint32_t)treasury);
        w.f32(inflation);
        w.str(capital);
        return true;
    }
    bool load(ByteReader &r, int saved) override {
        if (saved > version_) return false;          // written by a newer build: refuse, do not guess
        treasury = (int)r.u32();
        inflation = r.f32();
        capital = r.str();
        loaded_from = saved;
        return r.ok();
    }

    int treasury = 0; float inflation = 0.f; std::string capital; int loaded_from = -1;
private:
    int version_;
};

// A system with nothing to say: it must cost no block at all.
class SilentModule : public Module {
public:
    const char *name() const override { return "silent"; }
    int version() const override { return 1; }
};

// A system the loading build does not have.
class WeatherModule : public Module {
public:
    const char *name() const override { return "weather"; }
    int version() const override { return 1; }
    bool save(ByteWriter &w) const override { w.u32(7); w.f32(0.5f); return true; }
    bool load(ByteReader &r, int) override { seen = (int)r.u32(); return r.ok(); }
    int seen = -1;
};

static void test_registration() {
    ModuleRegistry reg;
    CHECK(reg.count() == 0, "a new registry is empty");
    auto *eco = (EconomyModule *)reg.add(std::make_unique<EconomyModule>());
    reg.add(std::make_unique<SilentModule>());
    CHECK(reg.count() == 2, "two modules registered, count %d", reg.count());
    CHECK(reg.find("economy") == eco, "find returns the registered module");
    CHECK(reg.find("nothing") == nullptr, "find on an absent module is null");

    Module *again = reg.add(std::make_unique<EconomyModule>());
    CHECK(reg.count() == 2, "a duplicate name does not register twice (count %d)", reg.count());
    CHECK(again == eco, "the duplicate registration returns the module already there");

    CHECK(reg.remove("silent"), "remove an existing module");
    CHECK(!reg.remove("silent"), "removing it twice fails");
    CHECK(reg.count() == 1, "count after removal %d", reg.count());
}

static void test_round_trip() {
    ModuleRegistry writer;
    auto *eco = (EconomyModule *)writer.add(std::make_unique<EconomyModule>());
    writer.add(std::make_unique<SilentModule>());        // writes nothing
    writer.add(std::make_unique<WeatherModule>());
    eco->treasury = 125000; eco->inflation = 0.0325f; eco->capital = "Amsterdam";

    std::vector<uint8_t> blob = writer.save_all();
    CHECK(blob.size() > 16, "a save of %zu bytes is too small", blob.size());

    // the same build reads it back exactly
    ModuleRegistry reader;
    auto *eco2 = (EconomyModule *)reader.add(std::make_unique<EconomyModule>());
    auto *wx2  = (WeatherModule *)reader.add(std::make_unique<WeatherModule>());
    LoadReport rep;
    CHECK(reader.load_all(blob.data(), blob.size(), &rep), "load_all failed");
    CHECK(rep.blocks == 2, "2 blocks expected (silent writes none), got %d", rep.blocks);
    CHECK(rep.applied == 2, "%d applied", rep.applied);
    CHECK(rep.unknown == 0 && rep.rejected == 0 && rep.corrupt == 0, "clean load expected");
    CHECK(eco2->treasury == 125000, "treasury %d", eco2->treasury);
    CHECK(eco2->inflation > 0.03249f && eco2->inflation < 0.03251f, "inflation %f", eco2->inflation);
    CHECK(eco2->capital == "Amsterdam", "capital '%s'", eco2->capital.c_str());
    CHECK(eco2->loaded_from == 2, "loaded from version %d", eco2->loaded_from);
    CHECK(wx2->seen == 7, "weather payload %d", wx2->seen);
}

static void test_module_set_differences() {
    ModuleRegistry writer;
    auto *eco = (EconomyModule *)writer.add(std::make_unique<EconomyModule>(2));
    writer.add(std::make_unique<WeatherModule>());
    eco->treasury = 42; eco->capital = "Ragusa";
    std::vector<uint8_t> blob = writer.save_all();

    // a build WITHOUT weather: its block is skipped, named, and the rest still applies
    {
        ModuleRegistry reader;
        reader.add(std::make_unique<EconomyModule>(2));
        LoadReport rep;
        CHECK(reader.load_all(blob.data(), blob.size(), &rep), "load with a missing module should succeed");
        CHECK(rep.applied == 1 && rep.unknown == 1, "applied %d unknown %d", rep.applied, rep.unknown);
        CHECK(rep.unknown_names.size() == 1 && rep.unknown_names[0] == "weather",
              "the skipped block should be named");
        CHECK(((EconomyModule *)reader.find("economy"))->treasury == 42, "the known module still loaded");
    }
    // an OLDER build: the economy block was written by v2, this build only knows v1 - it
    // refuses its own block rather than misreading it, and says so
    {
        ModuleRegistry reader;
        reader.add(std::make_unique<EconomyModule>(1));
        reader.add(std::make_unique<WeatherModule>());
        LoadReport rep;
        reader.load_all(blob.data(), blob.size(), &rep);
        CHECK(rep.rejected == 1, "rejected %d", rep.rejected);
        CHECK(rep.rejected_names.size() == 1 && rep.rejected_names[0] == "economy", "the refusal should be named");
        CHECK(rep.applied == 1, "weather still applied (%d)", rep.applied);
        CHECK(((EconomyModule *)reader.find("economy"))->treasury == 0, "a refused block must not be half-read");
    }
}

static void test_corrupt_input() {
    ModuleRegistry reg;
    reg.add(std::make_unique<EconomyModule>());
    LoadReport rep;
    CHECK(!reg.load_all(nullptr, 0, &rep), "null input must fail");
    const uint8_t junk[16] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    CHECK(!reg.load_all(junk, sizeof junk, &rep), "bad magic must fail");
    CHECK(rep.corrupt == 1, "corrupt counted %d", rep.corrupt);

    // a truncated block: the header promises more payload than the file holds
    ModuleRegistry writer;
    auto *eco = (EconomyModule *)writer.add(std::make_unique<EconomyModule>());
    eco->capital = "Venice";
    std::vector<uint8_t> blob = writer.save_all();
    CHECK(!reg.load_all(blob.data(), blob.size() - 4, &rep), "a truncated save must fail, not read past the end");
}

int main(void) {
    test_registration();
    test_round_trip();
    test_module_set_differences();
    test_corrupt_input();
    printf(failures ? "module_test: %d failure(s)\n" : "module_test: all checks passed\n", failures);
    return failures ? 1 : 0;
}
