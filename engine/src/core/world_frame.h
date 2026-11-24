// The world frame (0.23.10, extraction): the geographic extents and the units every map in
// this program is laid out in - world units per degree, land-mask cells per degree and the
// grids derived from them. Engine code (core/util.hh Geo, render/occlusion) converts between
// longitude/latitude, world units and cells with these; the game's state type builds on them.
// They were the top of the game's types.h until the extraction began.
#ifndef MARE_CORE_WORLD_FRAME_H
#define MARE_CORE_WORLD_FRAME_H

// --------------------------------------------------------------------------
// world extents. widen these when adding continents (LM_W/LM_H are asserted at startup)

#define LON0   (-130.f)
#define LON1   (  46.f)
#define LAT0   ( -58.f)
#define LAT1   (  72.f)
// World units per degree. At 4 the playable extent was 704 x 520 units for ground rising ~9,
// a tenfold vertical exaggeration that made every mountain range read as a ridge of sticks and
// every ship a 46 km monster. WORLD_SCALE doubles the horizontal world without touching the
// heights, which halves both; the simulation's distances and the camera's ranges are expressed
// in terms of it (core/balance.h, gfx/camera.h) so gameplay is unchanged - a day's sail still
// covers the same degrees of ocean.
// 0.17: WORLD_SCALE 4 - the world is twice as wide again (16 units per degree), so a region
// the size of Istria or Dalmatia is a place and not a pixel - and the base grid is twice as
// fine (16 cells per degree, 2816x2080): coasts and islands rasterize at half the old step. The
// navigation and territory grids keep their old cell size (NAV_DIV 4, TERR_DIV 8), so the A*
// costs, the region segmentation and the save layout of those maps are untouched.
#define WORLD_SCALE    4.f      // raise to 6 for a 3x world; everything below follows
#define WORLD_K        (4.f * WORLD_SCALE)   // world units per degree
#define CELLS_PER_DEG  16       // land mask / heightmap resolution
#define LM_W  2816              // = (LON1-LON0)*CELLS_PER_DEG
#define LM_H  2080              // = (LAT1-LAT0)*CELLS_PER_DEG
#define NAV_DIV   4             // navigation grid = land mask / NAV_DIV (704x520, as before)
#define NAV_W  (LM_W/NAV_DIV)
#define NAV_H  (LM_H/NAV_DIV)
#define TERR_DIV  8             // territory map = land mask / TERR_DIV (352x260, as before)
#define TERR_W (LM_W/TERR_DIV)
#define TERR_H (LM_H/TERR_DIV)

#endif
