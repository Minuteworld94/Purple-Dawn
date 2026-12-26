// [spyro port] A level's textures and meshes made while its loading screen is still up (PC frame pacing; no change to
// what is drawn).
//
// The device texture of a raster and the device meshes of a geometry are made the first time they are drawn
// (platform/gfx/raster.h, Renderware/rpworld/RpAtomicPSGL.h). A level's first drawn frame draws a few hundred of each
// for the first time: 60 to 190 textures and up to 250 meshes, 25 to 40 ms on an RTX 3080 (DOTD_PERF_SAMPLE in
// tests/spyro_port/perf_test.cpp), so the level opened with a dropped frame or two. Here the textures and the level
// files' (native) geometries created during the level's load are made at the end of the load instead, a slice of
// about 4 ms per frame while the loading video plays on (a quarter second more of it). Online co-op steps both PCs frame
// for frame through a load, so there all of it is done in one frame and the frame count stays the same on both.
// DOTD_LEVEL_AHEAD=0 turns it off (everything made at its first draw, as before).
#pragma once

namespace spyro_port::ahead {

// CKGameLoop's mode 1 enter, once the old level is unloaded: what is created from here on is the new level's.
void BeginLevel();

// One loading frame's slice, called by mode 1 once the level and its loc files are in (no load running). True once
// everything is made (at once without a GL device: nothing to make).
bool Step();

}  // namespace spyro_port::ahead
