/* glad, compiled once, by the engine (0.23.7, todo 475). The GL device and anything else that
   calls GL in the program (the game's v3 UI and debug draw, until they go) resolve their entry
   points here. rhi_gl_load() is called by whoever made the context current - for the game,
   platform/app_bridge.cc right after the engine window is created. */
#define GLAD_GL_IMPLEMENTATION
#include "../../../../ext/ext-3rd/ext-0/ext-3rd/ext-glad/3rd/glad.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static int has_gl_extension(const char *name) {
    GLint count = 0;
    if (!glGetStringi || !glGetIntegerv) return 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char *extension = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (extension && strcmp(extension, name) == 0) return 1;
    }
    return 0;
}

int rhi_gl_load(void) {
    glad_glGetGraphicsResetStatus = NULL;
    int version = gladLoaderLoadGL();
    if (version > 0 && !glad_glGetGraphicsResetStatus) {
        const char *name = has_gl_extension("GL_ARB_robustness") ? "glGetGraphicsResetStatusARB" :
                           has_gl_extension("GL_KHR_robustness") ? "glGetGraphicsResetStatus" : NULL;
        if (name) {
            void *handle = glad_gl_dlopen_handle();
            if (handle) {
                struct _glad_gl_userptr userptr = glad_gl_build_userptr(handle);
                glad_glGetGraphicsResetStatus =
                    (PFNGLGETGRAPHICSRESETSTATUSPROC)glad_gl_get_proc(&userptr, name);
#if GLAD_PLATFORM_WIN32
                uintptr_t address = (uintptr_t)glad_glGetGraphicsResetStatus;
                if (address <= 3 || address == UINTPTR_MAX) glad_glGetGraphicsResetStatus = NULL;
#endif
                gladLoaderUnloadGL();
            }
        }
    }
    if (version <= 0) fprintf(stderr, "rhi_gl_load: no GL entry points (is a context current?)\n");
    return version;
}
