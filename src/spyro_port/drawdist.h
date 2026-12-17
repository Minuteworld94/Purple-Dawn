// [spyro port] Draw distance (PC Settings "Draw distance: Original / Max", dotd.ini draw_distance; Original by default).
// Ported from the Xbox 360 recomp (its spyro_drawdist.cpp and plume_renderer.cpp, WORK_LOGs 127 / 134 / 138 there). The
// game hides far things in these ways; Max turns them off (no pop-in: what the level has is drawn from anywhere):
//   1. the per-object distance limit (a node's squared limit +0x20 with its "distance cull" flags): CGeometry::EnqueueVisible,
//      CClone and CAnimatedClone - no limit;
//   2. the spawn pools' near / far fade (grass, flowers, rocks: ISpawnNode::CullAndUpdate) - no fade and no far cut, except
//      for records that fade from closer than 5 units (the light rays: in the original they only show close up, and all of
//      a level's rays at once are a yellow glare);
//   3. sphere zones (a view distance in practice: CZoneNode) count as "inside" - not the box zones, which are area logic;
//   4. the main (near) camera's far plane (CameraContext::SetClipPlanes): on the PS3 it is at the same time the frustum's
//      far plane (what is culled), the GPU's far clip of the near pass and the hand-over distance of the shaders' fade into
//      the far camera's background picture (ShaderUniform kPscFarCamera) - pushed out to kMaxFar, the near plane kept;
//   5. the fog's end (ShaderUniform FillFogParams) 4 times further out (its start kept): with nothing culled any more the
//      far objects would else fade into the haze.
// Visual only (the camera service, the game logic and the co-op simulation see the game's own values).
#pragma once

namespace spyro_port::drawdist {

bool Max();

// 1: the squared distance limit to use (no limit with Max).
float ObjectLimitSquared(float original);
// 2: whether a spawn pool record with this squared fade start keeps the game's fade and far cut.
bool SpawnPoolKeepsFade(float nearSquared);
// 3: a sphere zone holds the camera.
bool SphereZonesHold();
// 4: the main camera's far plane for the game's far plane.
float MainFarPlane(float original);
// 5: the fog end for the game's fog start / end.
float FogEnd(float start, float end);

}  // namespace spyro_port::drawdist
