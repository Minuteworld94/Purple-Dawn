// [spyro port] Lock-on camera (PC Settings "Lock-on camera", dotd.ini lockon_camera; off by default). Ported from the
// Xbox 360 recomp (its spyro_lockon.cpp, WORK_LOG 123 there): R3 locks the camera onto the nearest enemy in the fight;
// the camera then swings around Spyro to look past him at it. R3 again, the enemy dying or leaving, going too far away
// or a cutscene taking the camera ends it. Off in online co-op (each side would see its own camera; the lockstep
// simulation must not depend on it - and it does not: only the camera's output pose and its heading are changed).
#pragma once
#include <cstdint>

class CKSrvCamera;

namespace spyro_port::lockon {

// CKSrvCamera::UpdateFrame, right after "the real pose is the calculation pose": while locked (and while easing back),
// rewrites the real pose (eye, look-at point, axes) and the heading Spyro's controls follow. True when it did: the
// camera node then takes the real pose through LookAtPoint (not the calculation axes).
bool OverrideView(CKSrvCamera* camera, float frameTime);

// The point above the locked enemy for the target marker (the 2D overlay projects it), when there is one this frame.
bool MarkerPoint(float out[3]);

// The pad filter's part (spyro_port.cpp): R3 noted and taken from the game while the lock-on is on (port 0).
void FilterPad(int port, uint16_t words[24]);

// Test hooks (tests/spyro_port): the enemy locked onto (null: none), and the R3 press as the pad filter sees it.
const void* Target();
void PressForTest();

}  // namespace spyro_port::lockon
