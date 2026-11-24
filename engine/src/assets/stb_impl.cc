// stb_image, compiled once for everything that links the engine (0.23.4).
//
// The asset runtime decodes a glTF's embedded textures through stb. Until now every program
// that linked the engine carried its own copy of the implementation - the editor had one, the
// standalone sample had one, and each new program discovered the need by failing to link
// (stbi_load_from_memory, unresolved). It is one target now: `mare_stb`.
//
// Not folded into mare_engine itself, and the reason is the game: the v3 framework compiles its
// own stb into the game executable, so an engine that also defined those symbols would make the
// game fail to link with duplicates. Everything EXCEPT the game links mare_stb; the game keeps
// taking it from the framework until the framework goes (todo rows 426-430).
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "../../../ext/ext-image/ext-image/3rd/stb_image.h"
