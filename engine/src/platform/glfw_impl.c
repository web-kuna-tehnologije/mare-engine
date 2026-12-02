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
