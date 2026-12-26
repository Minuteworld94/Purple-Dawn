// [spyro port] The resolution and the screen shape changed while the game runs: PC Settings' Resolution and Screen shape
// rows (A applies the picked one), no restart.
//
// The same shape (the game keeps its frame buffer, e.g. 1920x1080 -> 3840x2160): only the device's pixels change
// (gfx::SetPixelSize, as the web and Android builds' resolution lists do). Another shape (16:9, 21:9, 32:9): the game's
// frame buffer size changes too (gfx::SetScreenSize), then the original's own refresh for that, dead on the PS3
// (CameraContext::RefreshFrameBuffersIfResized 0xa5160): the camera context's rasters made again at the new size, the
// field of view applied again for the new aspect (Hor+), and the 2D screen with every Flash interface's layout refreshed
// (CManager2d::ChangeCam -> UpdateScreen -> CKFlashManager::RefreshSize); the video renderer's viewport size
// (PS3Video_CreateShader, else the videos stay placed for the old size). The post effects' rasters follow by themselves
// (CKPBuffer::EnsureRenderTargets compares the frame buffer's size every frame). The window takes the new picture's size
// (sdl::FitWindowToPicture). Applied between frames, at CKGameLoop::RunFrame's start. Not in online co-op (both PCs keep
// 1280x720; PC Settings does not open there either).
#pragma once

namespace spyro_port::screen {

// Asks for width x height pixels (0 x 0: the PS3's 1280x720) from the next frame on.
void Request(int width, int height);
// CKGameLoop::RunFrame's start: a requested size applied.
void ApplyPending();

}  // namespace spyro_port::screen
