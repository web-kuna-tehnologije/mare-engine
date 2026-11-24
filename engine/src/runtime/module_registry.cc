#include "module_registry.hh"

#include <cstring>

#include "../core/diag.h"

namespace mare::runtime {

// --- bytes -----------------------------------------------------------------

void ByteWriter::f32(float v) { uint32_t b; memcpy(&b, &v, 4); u32(b); }

void ByteWriter::bytes(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    buf_.insert(buf_.end(), b, b + n);
}

uint8_t ByteReader::u8() {
    if (i_ >= n_) { ok_ = false; return 0; }
    return p_[i_++];
}
uint16_t ByteReader::u16() { uint16_t a = u8(); return (uint16_t)(a | ((uint16_t)u8() << 8)); }
uint32_t ByteReader::u32() { uint32_t a = u16(); return a | ((uint32_t)u16() << 16); }
float ByteReader::f32() { uint32_t b = u32(); float v; memcpy(&v, &b, 4); return v; }

std::string ByteReader::str() {
    uint16_t n = u16();
    std::string s;
    s.reserve(n);
    for (uint16_t i = 0; i < n; ++i) s.push_back((char)u8());
    return s;
}

bool ByteReader::bytes(void *dst, size_t n) {
    if (i_ + n > n_) { ok_ = false; return false; }
    memcpy(dst, p_ + i_, n);
    i_ += n;
    return true;
}

// --- the registry ----------------------------------------------------------

Module *ModuleRegistry::add(std::unique_ptr<Module> m) {
    if (!m) return nullptr;
    if (Module *dup = find(m->name())) {
        LOG_WARN("runtime", "module '%s' is already registered (v%d): the second registration is ignored",
                 dup->name(), dup->version());
        return dup;
    }
    Module *raw = m.get();
    modules_.push_back(std::move(m));
    raw->on_register();
    LOG_DEBUG("runtime", "module '%s' v%d registered (%d in this build)", raw->name(), raw->version(), count());
    return raw;
}

bool ModuleRegistry::remove(const char *name) {
    if (!name) return false;
    for (size_t i = 0; i < modules_.size(); ++i) {
        if (strcmp(modules_[i]->name(), name)) continue;
        modules_[i]->on_remove();
        modules_.erase(modules_.begin() + (long)i);
        return true;
    }
    return false;
}

Module *ModuleRegistry::find(const char *name) const {
    if (!name) return nullptr;
    for (const auto &m : modules_) if (!strcmp(m->name(), name)) return m.get();
    return nullptr;
}

// "MARE" | block count | [ name | version | payload length | payload ] *
void ModuleRegistry::tick_all(float dt) {
    for (auto &m : modules_) if (m->enabled) m->on_tick(dt);
}

std::vector<uint8_t> ModuleRegistry::save_all() const {
    ByteWriter head;
    ByteWriter blocks;
    uint32_t n = 0;
    for (const auto &m : modules_) {
        ByteWriter payload;
        if (!m->save(payload)) continue;             // nothing to say: no block at all
        blocks.str(m->name());
        blocks.u32((uint32_t)m->version());
        blocks.u32((uint32_t)payload.size());
        blocks.bytes(payload.data().data(), payload.size());
        ++n;
    }
    head.u32(MAGIC);
    head.u32(n);
    std::vector<uint8_t> out = head.data();
    out.insert(out.end(), blocks.data().begin(), blocks.data().end());
    return out;
}

bool ModuleRegistry::load_all(const uint8_t *data, size_t n, LoadReport *report) {
    LoadReport local;
    LoadReport &rep = report ? *report : local;
    rep = LoadReport{};
    if (!data || n < 8) { rep.corrupt = 1; LOG_WARN("runtime", "module save: %zu bytes is not a save", n); return false; }

    ByteReader r(data, n);
    if (r.u32() != MAGIC) { rep.corrupt = 1; LOG_WARN("runtime", "module save: bad magic"); return false; }
    uint32_t count = r.u32();
    rep.blocks = (int)count;

    for (uint32_t i = 0; i < count && r.ok(); ++i) {
        std::string name = r.str();
        uint32_t version = r.u32();
        uint32_t len = r.u32();
        if (!r.ok() || len > r.left()) {
            rep.corrupt++;
            LOG_WARN("runtime", "module save: block '%s' claims %u bytes, %zu left", name.c_str(), len, r.left());
            return false;
        }
        const uint8_t *payload = data + (n - r.left());
        Module *m = find(name.c_str());
        if (!m) {                                   // a system this build does not have: skip it
            rep.unknown++;
            rep.unknown_names.push_back(name);
            r.skip(len);
            continue;
        }
        ByteReader sub(payload, len);
        if (m->load(sub, (int)version)) rep.applied++;
        else { rep.rejected++; rep.rejected_names.push_back(name); }
        r.skip(len);                                 // the module reads its own block; we move past it
    }

    LOG_INFO("runtime", "module save: %d block(s) - %d applied, %d unknown, %d rejected, %d corrupt",
             rep.blocks, rep.applied, rep.unknown, rep.rejected, rep.corrupt);
    return rep.corrupt == 0;
}

}  // namespace mare::runtime
