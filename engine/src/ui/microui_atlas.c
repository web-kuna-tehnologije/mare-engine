/* microui's font/icon atlas (0.23.8). The vendored sheet uses C99 designated initialisers,
   which a C++ translation unit cannot parse, so it is compiled as C here and reached through
   these four accessors - the same trick v3 got for free by being one big C unit. */
#include "../../../ext/ext-ui/ext-microui/3rd/microui.h"
#include "../../../ext/ext-ui/ext-microui/3rd/microui_atlas.inl"

const unsigned char *mare_ui_atlas_pixels(void) { return atlas_texture; }
const mu_Rect       *mare_ui_atlas_rects(void)  { return atlas; }
void mare_ui_atlas_size(int *w, int *h)         { *w = ATLAS_WIDTH; *h = ATLAS_HEIGHT; }
void mare_ui_atlas_ids(int *white, int *font)   { *white = ATLAS_WHITE; *font = ATLAS_FONT; }
