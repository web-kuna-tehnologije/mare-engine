// Modules and versioned saves (0.23.4, scope item 19).
//
// "Add module registration and versioned serialization so games can enable only the systems
// they need." Two halves of one problem:
//
//   * a game should be able to leave a system out, and the engine should not care;
//   * a save written by a build with one set of systems must load into a build with another -
//     an older module, a newer module, a module that is simply not there any more.
//
// A Module is an abstract class with a name, a version and save/load. The registry owns them
// in registration order, and the save format is a sequence of self-describing blocks:
//
//     "MARE" u32  block_count u32
//     [ name_len u16 | name | version u32 | payload_len u32 | payload ] * n
//
// So a loader can skip what it does not know (counted and reported, never fatal), hand a
// module its own payload with the version that wrote it, and let that module decide whether it
// can read an older layout. Nothing in the engine has to know what any payload means.
//
// Ownership: an EngineContext owns the registry, as it owns everything else (scope item 4).

#ifndef MARE_RUNTIME_MODULE_REGISTRY_HH
#define MARE_RUNTIME_MODULE_REGISTRY_HH

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mare::runtime {

// --- the bytes -------------------------------------------------------------
// Small, explicit, little-endian by construction: a save written on one machine must load on
// another, so nothing here memcpys a struct or trusts the host's byte order.
class ByteWriter {
public:
    void u8(uint8_t v)   { buf_.push_back(v); }
    void u16(uint16_t v) { u8((uint8_t)(v & 0xFF)); u8((uint8_t)(v >> 8)); }
    void u32(uint32_t v) { u16((uint16_t)(v & 0xFFFF)); u16((uint16_t)(v >> 16)); }
    void f32(float v);
    void str(const std::string &s) { u16((uint16_t)s.size()); for (char c : s) u8((uint8_t)c); }
    void bytes(const void *p, size_t n);
    const std::vector<uint8_t> &data() const { return buf_; }
    size_t size() const { return buf_.size(); }
private:
    std::vector<uint8_t> buf_;
};

class ByteReader {
public:
    ByteReader(const uint8_t *p, size_t n) : p_(p), n_(n) {}
    bool ok() const { return ok_; }
    size_t left() const { return n_ > i_ ? n_ - i_ : 0; }
    uint8_t  u8();
    uint16_t u16();
    uint32_t u32();
    float    f32();
    std::string str();
    bool     bytes(void *dst, size_t n);
    void     skip(size_t n) { if (i_ + n > n_) { ok_ = false; i_ = n_; } else i_ += n; }
private:
    const uint8_t *p_; size_t n_, i_ = 0; bool ok_ = true;
};

// --- a module --------------------------------------------------------------
class Module {
public:
    virtual ~Module() = default;
    virtual const char *name() const = 0;      // stable: it is the key in every save
    virtual int version() const = 0;           // rises when this module's payload changes

    // Write this module's state. Return false to write no block at all (a system with nothing
    // to say costs nothing in the file).
    virtual bool save(ByteWriter &w) const { (void)w; return false; }

    // Read a block this module wrote, at the version that wrote it. Return false when the
    // version is one this build cannot read - the loader reports it and carries on.
    virtual bool load(ByteReader &r, int saved_version) { (void)r; (void)saved_version; return true; }

    virtual void on_register() {}
    virtual void on_remove() {}

    // 0.23.11 (scope items 15 + 19): a module may be a SYSTEM with a fixed-step tick. The
    // registry ticks them in registration order and skips the ones switched off - which is what
    // "games can enable only the systems they need" means at run time, not just at link time.
    virtual void on_tick(float dt) { (void)dt; }
    bool enabled = true;
};

// What a load did, so a caller can tell the player (or a test can assert) rather than guess.
struct LoadReport {
    int blocks = 0, applied = 0, unknown = 0, rejected = 0, corrupt = 0;
    std::vector<std::string> unknown_names, rejected_names;
};

class ModuleRegistry {
public:
    Module *add(std::unique_ptr<Module> m);    // registration order is save order
    bool    remove(const char *name);
    Module *find(const char *name) const;
    int     count() const { return (int)modules_.size(); }
    Module *at(int i) const { return i >= 0 && i < (int)modules_.size() ? modules_[i].get() : nullptr; }

    void tick_all(float dt);                   // every enabled module's on_tick, in registration order

    std::vector<uint8_t> save_all() const;
    bool load_all(const uint8_t *data, size_t n, LoadReport *report = nullptr);

    static constexpr uint32_t MAGIC = 0x4552414D;   // 'MARE', little-endian
private:
    std::vector<std::unique_ptr<Module>> modules_;
};

}  // namespace mare::runtime

#endif
