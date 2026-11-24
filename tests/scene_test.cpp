// Headless checks for mare::runtime::Scene (runtime/scene.hh, todo 410 / scope item 10).
// Stable handles, hierarchy, world transforms and the save/load round trip. No GL, no assets.
//
//   Build.bat test / ctest -R scene_test
#include <cstdio>
#include <cmath>
#include <cstring>

#include "runtime/scene.hh"

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

using namespace mare::runtime;

static void test_handles() {
    Scene s;
    NodeId a = s.create("a"), b = s.create("b");
    CHECK(s.count() == 2, "two nodes, got %d", s.count());
    CHECK(s.alive(a) && s.alive(b), "both live");
    CHECK(a != b, "ids differ");
    CHECK(s.get(a) && s.get(a)->name == "a", "a node knows its name");

    s.destroy(a);
    CHECK(!s.alive(a), "a destroyed handle is not alive");
    CHECK(s.get(a) == nullptr, "and resolves to nothing");
    CHECK(s.count() == 1, "one node left, got %d", s.count());

    NodeId c = s.create("c");                       // reuses a's slot
    CHECK(s.alive(c), "the new node is live");
    CHECK(c != a, "a reused slot gets a new generation - the old handle stays stale");
    CHECK(!s.alive(a), "the old handle is STILL stale after the slot is reused");
    CHECK(s.get(c)->name == "c", "the reused slot holds the new node");

    CHECK(s.find("c") == c, "find by name");
    CHECK(!s.find("nothing").valid(), "find of a missing name is invalid");
    CHECK(!NodeId{}.valid(), "a default NodeId is none");
}

static void test_hierarchy() {
    Scene s;
    NodeId root = s.create("root"), mid = s.create("mid", root), leaf = s.create("leaf", mid);
    CHECK(s.depth(root) == 0 && s.depth(mid) == 1 && s.depth(leaf) == 2, "depths 0/1/2");
    CHECK(s.roots().size() == 1, "one root, got %zu", s.roots().size());
    CHECK(s.children(root).size() == 1 && s.children(mid).size() == 1, "one child each");

    CHECK(!s.set_parent(root, leaf), "a cycle must be refused");
    CHECK(!s.set_parent(root, root), "a node cannot parent itself");
    CHECK(s.set_parent(leaf, root), "reparenting to a valid node is allowed");
    CHECK(s.depth(leaf) == 1, "after reparenting the leaf is one deep, got %d", s.depth(leaf));

    s.destroy(root);                                 // takes the subtree with it
    CHECK(s.count() == 0, "destroying a root destroys its children, %d left", s.count());
}

static void test_transforms() {
    Scene s;
    NodeId a = s.create("a");
    s.get(a)->local.position = vec3{ 10, 0, 0 };
    NodeId b = s.create("b", a);
    s.get(b)->local.position = vec3{ 0, 0, 5 };

    vec3 wa = s.world_position(a), wb = s.world_position(b);
    CHECK(fabsf(wa.x - 10.f) < 1e-4f, "parent world x 10, got %f", wa.x);
    CHECK(fabsf(wb.x - 10.f) < 1e-4f && fabsf(wb.z - 5.f) < 1e-4f,
          "child world is parent + local: want (10,0,5), got (%f,%f,%f)", wb.x, wb.y, wb.z);

    // a quarter turn about Y on the parent carries the child round with it
    s.get(a)->local.rotation = vec3{ 0, 1.5707963f, 0 };
    wb = s.world_position(b);
    CHECK(fabsf(wb.x - 15.f) < 1e-3f && fabsf(wb.z) < 1e-3f,
          "a 90 deg parent turn puts the child at (15,0,0), got (%f,%f,%f)", wb.x, wb.y, wb.z);

    // scale on the parent scales the child's offset
    s.get(a)->local.rotation = vec3{ 0, 0, 0 };
    s.get(a)->local.scale = vec3{ 2, 2, 2 };
    wb = s.world_position(b);
    CHECK(fabsf(wb.z - 10.f) < 1e-3f, "a parent scale of 2 doubles the child's offset, got %f", wb.z);
}

static void test_serialization() {
    Scene s;
    NodeId root = s.create("fleet");
    s.get(root)->local.position = vec3{ 1.5f, 0.f, -2.25f };
    s.get(root)->tag = 42;
    NodeId ship = s.create("carrack", root);
    s.get(ship)->asset = "war_carrack_hull";
    s.get(ship)->local.rotation = vec3{ 0, 0.5f, 0 };
    s.get(ship)->visible = false;
    NodeId mast = s.create("mast", ship);
    s.get(mast)->local.position = vec3{ 0, 3, 0 };

    std::string text = s.to_text();
    CHECK(text.find("mare_scene 1") == 0, "the text names its format and version");

    Scene t;
    CHECK(t.from_text(text.c_str()), "the text parses back");
    CHECK(t.count() == 3, "three nodes came back, got %d", t.count());
    NodeId r2 = t.find("fleet"), s2 = t.find("carrack"), m2 = t.find("mast");
    CHECK(r2.valid() && s2.valid() && m2.valid(), "every node is found by name");
    CHECK(t.get(r2)->tag == 42, "the tag survives");
    CHECK(t.get(s2)->asset == "war_carrack_hull", "the asset binding survives");
    CHECK(t.get(s2)->visible == false, "the visible flag survives");
    CHECK(t.depth(m2) == 2, "the hierarchy survives (depth %d)", t.depth(m2));
    vec3 p = t.get(r2)->local.position;
    CHECK(fabsf(p.x - 1.5f) < 1e-5f && fabsf(p.z + 2.25f) < 1e-5f, "the transform survives (%f,%f,%f)", p.x, p.y, p.z);
    vec3 wm_a = s.world_position(mast), wm_b = t.world_position(m2);
    CHECK(fabsf(wm_a.x - wm_b.x) < 1e-4f && fabsf(wm_a.y - wm_b.y) < 1e-4f && fabsf(wm_a.z - wm_b.z) < 1e-4f,
          "world positions match after a round trip");

    CHECK(!t.from_text("something else entirely"), "a file that is not a scene is refused");
}

int main(void) {
    printf("scene_test: the generic scene graph (todo 410)\n");
    test_handles();
    test_hierarchy();
    test_transforms();
    test_serialization();
    printf(failures ? "scene_test: %d failure(s)\n" : "scene_test: all checks passed\n", failures);
    return failures ? 1 : 0;
}
