// [spyro port] The PC port's own features on top of the decompilation (the Spyro dotd native port; WORK_LOG there).
// Everything here is an option of the PC Settings screen and off by default (dotd.ini keys in platform/config.h): with
// the defaults the game is the PS3 original. The game code calls in at a few marked places ("[spyro port]"):
//   CKSrvCamera::UpdateFrame   -> lockon::OverrideView      (lockon.h)
//   CPostRenderingFx::Render   -> bloom / motion blur bits  (config only)
//   CManager2d::RenderMsgBox   -> DrawOverlay               (the lock-on marker, the PC Settings screen)
//   CManager2d font loading    -> buttons::PatchFontTextures (button_prompts.h)
//   cellPadGetData             -> the pad filter            (installed by EnsureInit)
#pragma once
#include <cstdint>

class CManager2d;

namespace spyro_port {

// Installs the pad filter (once; any thread). The hooks call it, so nothing has to at start-up.
void EnsureInit();

// After the game's 2D (its menus, the system message box, the FPS counter): the lock-on marker and the PC Settings
// screen, in the 2D device's coordinates (x 0..aspect left to right, y 0..1 bottom to top).
void DrawOverlay(CManager2d* manager);

}  // namespace spyro_port
