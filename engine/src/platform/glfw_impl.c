/* GLFW3 itself, compiled once (ext/ext-3rd/ext-glfw3). The vendored tree carries a unity file
   (glob.c) that includes every platform source; each is guarded by the _GLFW_<platform> macro,
   so exactly one platform compiles. This is the same compilation the v3 framework does for its
   own app backend - which is why a program links either v3 or this, never both. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
#if defined(_WIN32)
#  define _GLFW_WIN32
#elif defined(__APPLE__)
#  define _GLFW_COCOA
#else
#  define _GLFW_X11
#endif
#include "../../../ext/ext-3rd/ext-glfw3/glob.c"

/* In-place GL context replacement (window_glfw.cc, Window::recreate_context). GLFW has no API to
   give a window a new context, but on Windows a WGL context is independent of the window: any
   context created for the window's HDC (whose pixel format GLFW set once, for good) can be made
   current on it. So this makes a context with the same attributes GLFW's _glfwCreateContextWGL
   builds, and - once the caller has its entry points - puts the new HGLRC into the window's
   context state, which is all GLFW consults afterwards:
     glfwMakeContextCurrent -> makeContextCurrentWGL: wglMakeCurrent(wgl.dc, wgl.handle)
     glfwSwapBuffers        -> swapBuffersWGL: SwapBuffers(wgl.dc) (the DC, not the context)
     glfwSwapInterval       -> swapIntervalWGL: wglSwapIntervalEXT on the current context
     glfwDestroyWindow      -> destroyContextWGL: wglDeleteContext(wgl.handle)
   GLFW's current-context slot keeps pointing at the same window throughout. */
#if defined(_WIN32)
typedef struct mare_wgl_request {
    int major, minor;        /* 1.0 = no version attribute (the driver's newest), as in GLFW */
    int core, debug, no_error, robust;
} mare_wgl_request;

#ifndef GL_RESET_NOTIFICATION_STRATEGY_ARB
#define GL_RESET_NOTIFICATION_STRATEGY_ARB 0x8256
#endif
#ifndef GL_LOSE_CONTEXT_ON_RESET_ARB
#define GL_LOSE_CONTEXT_ON_RESET_ARB 0x8252
#endif

static void mare_wgl_refresh_entry_points(_GLFWwindow *window) {
    window->context.GetIntegerv = (PFNGLGETINTEGERVPROC) window->context.getProcAddress("glGetIntegerv");
    window->context.GetString = (PFNGLGETSTRINGPROC) window->context.getProcAddress("glGetString");
    window->context.GetStringi = (PFNGLGETSTRINGIPROC) window->context.getProcAddress("glGetStringi");
}

/* A new context for the window's DC, current on return (the old one stays alive, not current).
   NULL, with the old context current again, when WGL cannot make one with these attributes. */
void *mare_glfw_wgl_create_context(GLFWwindow *handle, const mare_wgl_request *req) {
    _GLFWwindow *window = (_GLFWwindow *) handle;
    int attribs[16], index = 0, flags = 0, mask = 0;
    HGLRC context;
    if (!_glfw.initialized || !window || !req || _glfw.platform.platformID != GLFW_PLATFORM_WIN32 ||
        window->context.client != GLFW_OPENGL_API || window->context.source != GLFW_NATIVE_CONTEXT_API ||
        !window->context.wgl.dc || !window->context.wgl.handle || !_glfw.wgl.ARB_create_context)
        return NULL;
    if (req->core) {
        if (!_glfw.wgl.ARB_create_context_profile) return NULL;
        mask |= WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
    }
    if (req->debug) flags |= WGL_CONTEXT_DEBUG_BIT_ARB;
    if (req->robust) {
        if (!_glfw.wgl.ARB_create_context_robustness) return NULL;
        attribs[index++] = WGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB;
        attribs[index++] = WGL_LOSE_CONTEXT_ON_RESET_ARB;
        flags |= WGL_CONTEXT_ROBUST_ACCESS_BIT_ARB;
    }
    if (req->no_error && _glfw.wgl.ARB_create_context_no_error) {
        attribs[index++] = WGL_CONTEXT_OPENGL_NO_ERROR_ARB;
        attribs[index++] = GLFW_TRUE;
    }
    if (req->major != 1 || req->minor != 0) {
        attribs[index++] = WGL_CONTEXT_MAJOR_VERSION_ARB; attribs[index++] = req->major;
        attribs[index++] = WGL_CONTEXT_MINOR_VERSION_ARB; attribs[index++] = req->minor;
    }
    if (flags) { attribs[index++] = WGL_CONTEXT_FLAGS_ARB; attribs[index++] = flags; }
    if (mask) { attribs[index++] = WGL_CONTEXT_PROFILE_MASK_ARB; attribs[index++] = mask; }
    attribs[index++] = 0; attribs[index++] = 0;

    context = wglCreateContextAttribsARB(window->context.wgl.dc, NULL, attribs);
    if (!context) return NULL;
    if (!wglMakeCurrent(window->context.wgl.dc, context)) {
        wglDeleteContext(context);
        wglMakeCurrent(window->context.wgl.dc, window->context.wgl.handle);
        _glfwPlatformSetTls(&_glfw.contextSlot, window);
        return NULL;
    }
    _glfwPlatformSetTls(&_glfw.contextSlot, window);
    mare_wgl_refresh_entry_points(window);
    if (req->robust) {      /* the driver must really report resets, or recovery cannot work */
        GLint strategy = 0;
        if (window->context.GetIntegerv) window->context.GetIntegerv(GL_RESET_NOTIFICATION_STRATEGY_ARB, &strategy);
        if (strategy != GL_LOSE_CONTEXT_ON_RESET_ARB) {
            wglMakeCurrent(window->context.wgl.dc, window->context.wgl.handle);
            wglDeleteContext(context);
            mare_wgl_refresh_entry_points(window);
            return NULL;
        }
    }
    return context;
}

/* The new context is usable: the window owns it from now on and the old one is deleted. */
void mare_glfw_wgl_adopt_context(GLFWwindow *handle, void *context) {
    _GLFWwindow *window = (_GLFWwindow *) handle;
    HGLRC previous = window->context.wgl.handle;
    window->context.wgl.handle = (HGLRC) context;
    if (wglGetCurrentContext() != (HGLRC) context)
        wglMakeCurrent(window->context.wgl.dc, (HGLRC) context);
    _glfwPlatformSetTls(&_glfw.contextSlot, window);
    if (previous && previous != (HGLRC) context) wglDeleteContext(previous);
}

/* The new context is not wanted after all: the old one is current again, the new one deleted. */
void mare_glfw_wgl_discard_context(GLFWwindow *handle, void *context) {
    _GLFWwindow *window = (_GLFWwindow *) handle;
    wglMakeCurrent(window->context.wgl.dc, window->context.wgl.handle);
    _glfwPlatformSetTls(&_glfw.contextSlot, window);
    if (context && (HGLRC) context != window->context.wgl.handle) wglDeleteContext((HGLRC) context);
    mare_wgl_refresh_entry_points(window);
}
#endif
