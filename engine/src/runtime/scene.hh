// mare::runtime::Scene - the generic scene graph (0.23.8, todo 410 / scope item 10).
//
// "Generic scene and entity APIs: stable IDs, transforms, components, hierarchy,
// serialization, editor interoperability." This is that, and deliberately nothing more: it
// knows about nodes, parents, transforms and names. It does not know what a ship is, it does
// not draw, and it holds no game state - the game and the editor put their own meaning on top
// through the asset binding and the integer tag.
//
// Handles, not pointers. A NodeId carries an index and a generation, so a handle to a node that
// has been destroyed is detectably stale rather than quietly pointing at its replacement -
// which is the property an editor needs when something is deleted while a panel still refers
// to it. Indices are reused; generations are not.
#ifndef MARE_RUNTIME_SCENE_HH
#define MARE_RUNTIME_SCENE_HH

#include "../core/math.hh"

#include <cstdint>
#include <string>
#include <vector>

namespace mare::runtime {

struct NodeId {
    uint32_t index = 0;
    uint32_t generation = 0;            // 0 = never used: an all-zero NodeId is "none"
    bool valid() const { return generation != 0; }
    bool operator==(const NodeId &o) const { return index == o.index && generation == o.generation; }
    bool operator!=(const NodeId &o) const { return !(*this == o); }
};

// Position, rotation (radians, applied Y then X then Z) and scale - what an editor edits.
struct Transform {
    vec3  position{ 0, 0, 0 };
    vec3  rotation{ 0, 0, 0 };
    vec3  scale{ 1, 1, 1 };
};

struct Node {
    std::string name;
    Transform   local;
    NodeId      parent;
    std::string asset;                  // what to draw, by asset name; empty = a pure transform
    int32_t     tag = 0;                // the caller's own meaning (a game id, an editor flag)
    bool        visible = true;
};

class Scene {
public:
    // lifetime
    NodeId create(const char *name, NodeId parent = NodeId{});
    void   destroy(NodeId id);                 // its children are destroyed with it
    bool   alive(NodeId id) const;
    int    count() const { return live_; }
    void   clear();

    // access; the pointers are valid until the next create()/destroy()
    Node       *get(NodeId id);
    const Node *get(NodeId id) const;
    NodeId      find(const char *name) const;
    std::vector<NodeId> roots() const;
    std::vector<NodeId> children(NodeId id) const;
    std::vector<NodeId> all() const;

    // hierarchy and transforms
    bool  set_parent(NodeId id, NodeId parent);    // false on a cycle or a stale handle
    mat44 local_matrix(NodeId id) const;
    mat44 world_matrix(NodeId id) const;           // local * parent's world (row-vector convention)
    vec3  world_position(NodeId id) const;
    int   depth(NodeId id) const;

    // Serialization (versioned, text): a scene written by this engine reads back into any later
    // one, and a human can read the file - which is what makes it usable as an editor document.
    bool save(const char *path) const;
    bool load(const char *path);                   // replaces the scene's contents
    std::string to_text() const;
    bool from_text(const char *text);

    static constexpr int FORMAT_VERSION = 1;

private:
    struct Slot {
        Node     node;
        uint32_t generation = 0;        // odd/non-zero = live; bumped on destroy
        bool     live = false;
    };
    std::vector<Slot> slots_;
    std::vector<uint32_t> free_;        // indices available for reuse
    int live_ = 0;

    bool is_ancestor(NodeId maybe_ancestor, NodeId of) const;
};

// the scene an EngineContext owns, for programs that want one without passing it around
Scene &scene();
void   scene_set_current(Scene *s);

}  // namespace mare::runtime

#endif
