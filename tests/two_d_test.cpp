#include "2d/scene2d.hh"
#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace mare::two_d;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static bool near(float a, float b) { return std::fabs(a - b) < 0.0001f; }

int main() {
    Sprite s;
    s.bounds = { 10, 20, 4, 2 };
    s.uv = { .25f, .5f, .5f, .25f };
    auto v = vertices(s);
    CHECK(near(v[0].x, 10) && near(v[0].y, 20));
    CHECK(near(v[4].x, 14) && near(v[4].y, 22));
    CHECK(near(v[4].u, .75f) && near(v[4].v, .75f));
    s.rotation = 3.14159265358979323846f / 2;
    v = vertices(s);
    CHECK(near(v[0].x, 13) && near(v[0].y, 19));

    Animation loop({ { {0, 0, .5f, 1}, .25 }, { {.5f, 0, .5f, 1}, .5 } });
    CHECK(near(loop.frame(0).uv.x, 0));
    CHECK(near(loop.frame(.25).uv.x, .5f));
    CHECK(near(loop.frame(.75).uv.x, 0));
    Animation once({ { {0, 0, 1, 1}, 1 }, { {.5f, 0, 1, 1}, 1 } }, false);
    CHECK(near(once.frame(9).uv.x, .5f));
    bool invalid = false;
    try { Animation bad({}, true); } catch (const std::invalid_argument &) { invalid = true; }
    CHECK(invalid);

    Tilemap map(2, 2, 16, 8);
    map.set(1, 0, 0);
    map.set(0, 1, 1);
    auto sprites = map.sprites({ {0, 0, .5f, 1}, {.5f, 0, .5f, 1} }, 5, 6);
    CHECK(sprites.size() == 2);
    CHECK(near(sprites[0].bounds.x, 21) && near(sprites[0].bounds.y, 6));
    CHECK(near(sprites[1].bounds.x, 5) && near(sprites[1].bounds.y, 14));
    invalid = false;
    try { map.sprites({}); } catch (const std::out_of_range &) { invalid = true; }
    CHECK(invalid);

    Body a, b;
    a.vx = 1; b.x = 1.5f; b.vx = -1;
    auto contact = collide(a, 1, b, 1);
    CHECK(contact.touched && contact.impulse);
    CHECK(a.vx < 0 && b.vx > 0);
    Body fixed; fixed.inverse_mass = 0; fixed.vx = 10;
    integrate(fixed, 1);
    CHECK(near(fixed.x, 0));
    integrate(a, .5f);
    CHECK(a.x < 0);

    invalid = false;
    try { Renderer renderer; } catch (const std::runtime_error &) { invalid = true; }
    CHECK(invalid);
    std::printf("two_d_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
