// mare::runtime::Scene (see scene.hh) - 0.23.8, todo 410.
#include "scene.hh"

extern "C" {
#include "../core/diag.h"
}

#include <cmath>
#include <cstdio>
#include <cstring>

namespace mare::runtime {
namespace {

Scene *g_current = nullptr;

// rotation about Y, then X, then Z, as a row-vector matrix (a point is a row: p * M)
mat44 euler_matrix(vec3 r) {
    float cy = std::cos(r.y), sy = std::sin(r.y);
    float cx = std::cos(r.x), sx = std::sin(r.x);
    float cz = std::cos(r.z), sz = std::sin(r.z);
    mat44 ry{ vec4{ cy, 0, -sy, 0 }, vec4{ 0, 1, 0, 0 }, vec4{ sy, 0, cy, 0 }, vec4{ 0, 0, 0, 1 } };
    mat44 rx{ vec4{ 1, 0, 0, 0 }, vec4{ 0, cx, sx, 0 }, vec4{ 0, -sx, cx, 0 }, vec4{ 0, 0, 0, 1 } };
    mat44 rz{ vec4{ cz, sz, 0, 0 }, vec4{ -sz, cz, 0, 0 }, vec4{ 0, 0, 1, 0 }, vec4{ 0, 0, 0, 1 } };
    return mat44_mul_mat44(mat44_mul_mat44(ry, rx), rz);
}

void escape_into(std::string &out, const std::string &s) {
    for (char c : s) {
        if (c == '\\' || c == '"') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else out += c;
    }
}

}  // namespace

NodeId Scene::create(const char *name, NodeId parent) {
    if (parent.valid() && !alive(parent)) parent = NodeId{};
    uint32_t idx;
    if (!free_.empty()) { idx = free_.back(); free_.pop_back(); }
    else { slots_.push_back(Slot{}); idx = (uint32_t)slots_.size() - 1; }
    Slot &s = slots_[idx];
    s.node = Node{};
    s.node.name = name ? name : "";
    s.node.parent = parent;
    s.generation = s.generation + 1;            // never reused: a stale handle stays stale
    if (s.generation == 0) s.generation = 1;
    s.live = true;
    ++live_;
    return NodeId{ idx, s.generation };
}

bool Scene::alive(NodeId id) const {
    return id.valid() && id.index < slots_.size() && slots_[id.index].live
        && slots_[id.index].generation == id.generation;
}

void Scene::destroy(NodeId id) {
    if (!alive(id)) return;
    for (NodeId c : children(id)) destroy(c);     // depth first: a subtree goes as one
    Slot &s = slots_[id.index];
    s.live = false;
    s.node = Node{};
    free_.push_back(id.index);
    --live_;
}

void Scene::clear() {
    slots_.clear(); free_.clear(); live_ = 0;
}

Node *Scene::get(NodeId id) { return alive(id) ? &slots_[id.index].node : nullptr; }
const Node *Scene::get(NodeId id) const { return alive(id) ? &slots_[id.index].node : nullptr; }

NodeId Scene::find(const char *name) const {
    if (!name) return NodeId{};
    for (uint32_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].live && slots_[i].node.name == name) return NodeId{ i, slots_[i].generation };
    return NodeId{};
}

std::vector<NodeId> Scene::all() const {
    std::vector<NodeId> v;
    for (uint32_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].live) v.push_back(NodeId{ i, slots_[i].generation });
    return v;
}

std::vector<NodeId> Scene::roots() const {
    std::vector<NodeId> v;
    for (uint32_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].live && !slots_[i].node.parent.valid()) v.push_back(NodeId{ i, slots_[i].generation });
    return v;
}

std::vector<NodeId> Scene::children(NodeId id) const {
    std::vector<NodeId> v;
    if (!alive(id)) return v;
    for (uint32_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].live && slots_[i].node.parent == id) v.push_back(NodeId{ i, slots_[i].generation });
    return v;
}

bool Scene::is_ancestor(NodeId maybe, NodeId of) const {
    NodeId p = alive(of) ? slots_[of.index].node.parent : NodeId{};
    while (p.valid() && alive(p)) {
        if (p == maybe) return true;
        p = slots_[p.index].node.parent;
    }
    return false;
}

bool Scene::set_parent(NodeId id, NodeId parent) {
    if (!alive(id)) return false;
    if (parent.valid()) {
        if (!alive(parent)) return false;
        if (parent == id || is_ancestor(id, parent)) return false;   // no cycles
    }
    slots_[id.index].node.parent = parent;
    return true;
}

mat44 Scene::local_matrix(NodeId id) const {
    const Node *n = get(id);
    if (!n) return mat44_identity();
    mat44 m = euler_matrix(n->local.rotation);
    // scale the rotation's rows, then put the translation in the last row (row-vector form)
    m.x = vec4{ m.x.x * n->local.scale.x, m.x.y * n->local.scale.x, m.x.z * n->local.scale.x, 0 };
    m.y = vec4{ m.y.x * n->local.scale.y, m.y.y * n->local.scale.y, m.y.z * n->local.scale.y, 0 };
    m.z = vec4{ m.z.x * n->local.scale.z, m.z.y * n->local.scale.z, m.z.z * n->local.scale.z, 0 };
    m.w = vec4{ n->local.position.x, n->local.position.y, n->local.position.z, 1 };
    return m;
}

mat44 Scene::world_matrix(NodeId id) const {
    const Node *n = get(id);
    if (!n) return mat44_identity();
    mat44 m = local_matrix(id);
    NodeId p = n->parent;
    int guard = 0;
    while (p.valid() && alive(p) && guard++ < 1024) {
        m = mat44_mul_mat44(m, local_matrix(p));      // child first: p = local * parent
        p = slots_[p.index].node.parent;
    }
    return m;
}

vec3 Scene::world_position(NodeId id) const {
    mat44 m = world_matrix(id);
    return vec3{ m.w.x, m.w.y, m.w.z };
}

int Scene::depth(NodeId id) const {
    int d = 0;
    const Node *n = get(id);
    while (n && n->parent.valid() && alive(n->parent)) { ++d; n = get(n->parent); }
    return d;
}

std::string Scene::to_text() const {
    std::string out;
    char buf[512];
    snprintf(buf, sizeof buf, "mare_scene %d\nnodes %d\n", FORMAT_VERSION, live_);
    out += buf;
    // Nodes are written by slot index with their parent's index, so the hierarchy survives a
    // round trip without needing the handles to be the same on the way back in.
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].live) continue;
        const Node &n = slots_[i].node;
        snprintf(buf, sizeof buf, "node %u parent %d tag %d visible %d\n", i,
                 n.parent.valid() ? (int)n.parent.index : -1, (int)n.tag, n.visible ? 1 : 0);
        out += buf;
        out += "  name \""; escape_into(out, n.name); out += "\"\n";
        out += "  asset \""; escape_into(out, n.asset); out += "\"\n";
        snprintf(buf, sizeof buf, "  t %.6g %.6g %.6g r %.6g %.6g %.6g s %.6g %.6g %.6g\n",
                 n.local.position.x, n.local.position.y, n.local.position.z,
                 n.local.rotation.x, n.local.rotation.y, n.local.rotation.z,
                 n.local.scale.x, n.local.scale.y, n.local.scale.z);
        out += buf;
    }
    return out;
}

bool Scene::from_text(const char *text) {
    if (!text) return false;
    int version = 0;
    if (sscanf(text, "mare_scene %d", &version) != 1) { LOG_WARN("scene", "not a scene file"); return false; }
    if (version > FORMAT_VERSION) { LOG_WARN("scene", "scene format %d is newer than this engine's %d", version, FORMAT_VERSION); return false; }
    clear();
    // first pass: every node at its own slot index, parents by index
    std::vector<int> parent_of;
    const char *p = text;
    char line[640];
    uint32_t cur = 0; bool have = false;
    auto ensure_slots = [&](uint32_t idx) {
        while (slots_.size() <= idx) slots_.push_back(Slot{});
    };
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len); line[len] = 0;
        p = e ? e + 1 : p + strlen(p);

        unsigned idx; int par, tag, vis;
        float tx, ty, tz, rx, ry, rz, sx, sy, sz;
        if (sscanf(line, "node %u parent %d tag %d visible %d", &idx, &par, &tag, &vis) == 4) {
            ensure_slots(idx);
            Slot &s = slots_[idx];
            s.node = Node{};
            s.generation = s.generation + 1; if (s.generation == 0) s.generation = 1;
            s.live = true; ++live_;
            s.node.tag = tag; s.node.visible = vis != 0;
            while ((int)parent_of.size() <= (int)idx) parent_of.push_back(-1);
            parent_of[idx] = par;
            cur = idx; have = true;
        } else if (have && !strncmp(line, "  name \"", 8)) {
            std::string v(line + 8); if (!v.empty() && v.back() == '"') v.pop_back();
            slots_[cur].node.name = v;
        } else if (have && !strncmp(line, "  asset \"", 9)) {
            std::string v(line + 9); if (!v.empty() && v.back() == '"') v.pop_back();
            slots_[cur].node.asset = v;
        } else if (have && sscanf(line, "  t %f %f %f r %f %f %f s %f %f %f",
                                  &tx, &ty, &tz, &rx, &ry, &rz, &sx, &sy, &sz) == 9) {
            Node &n = slots_[cur].node;
            n.local.position = vec3{ tx, ty, tz };
            n.local.rotation = vec3{ rx, ry, rz };
            n.local.scale = vec3{ sx, sy, sz };
        }
    }
    // second pass: parents, now that every slot exists
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].live) continue;
        int par = i < parent_of.size() ? parent_of[i] : -1;
        if (par >= 0 && (uint32_t)par < slots_.size() && slots_[par].live)
            slots_[i].node.parent = NodeId{ (uint32_t)par, slots_[par].generation };
    }
    for (uint32_t i = 0; i < slots_.size(); ++i) if (!slots_[i].live) free_.push_back(i);
    return true;
}

bool Scene::save(const char *path) const {
    FILE *f = fopen(path, "wb");
    if (!f) { LOG_WARN("scene", "cannot write %s", path); return false; }
    std::string s = to_text();
    size_t n = fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    if (n != s.size()) return false;
    LOG_INFO("scene", "saved %d node(s) to %s", live_, path);
    return true;
}

bool Scene::load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { LOG_WARN("scene", "cannot read %s", path); return false; }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    std::string buf((size_t)(len > 0 ? len : 0), '\0');
    size_t rd = len > 0 ? fread(&buf[0], 1, (size_t)len, f) : 0;
    fclose(f);
    buf.resize(rd);
    if (!from_text(buf.c_str())) return false;
    LOG_INFO("scene", "loaded %d node(s) from %s", live_, path);
    return true;
}

Scene &scene() {
    static Scene fallback;
    return g_current ? *g_current : fallback;
}
void scene_set_current(Scene *s) { g_current = s; }

}  // namespace mare::runtime
