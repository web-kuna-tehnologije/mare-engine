/* glad, compiled once, by the engine (0.23.7, todo 475). The GL device and anything else that
   calls GL in the program (the game's v3 UI and debug draw, until they go) resolve their entry
   points here. rhi_gl_load() is called by whoever made the context current - for the game,
   platform/app_bridge.cc right after the engine window is created. */
#define GLAD_GL_IMPLEMENTATION
#include "../../../../ext/ext-3rd/ext-0/ext-3rd/ext-glad/3rd/glad.h"
#include <stdio.h>

int rhi_gl_load(void) {
    static int version = 0;
    if (version > 0) return version;
    version = gladLoaderLoadGL();
    if (version <= 0) fprintf(stderr, "rhi_gl_load: no GL entry points (is a context current?)\n");
    return version;
}
