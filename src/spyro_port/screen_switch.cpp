// [spyro port] The resolution and the screen shape changed while the game runs (screen_switch.h).
#include "spyro_port/screen_switch.h"

#include <atomic>

#include "Renderware/rwcore/RwRaster.h"
#include "k2000/cameras/CameraContext.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/system/PS3Video.h"
#include "platform/gfx/device.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"
#include "platform/sdl/app.h"

namespace spyro_port::screen {
namespace {
std::atomic<bool> g_pending{false};
std::atomic<int> g_width{0}, g_height{0};
}  // namespace

void Request(int width, int height) {
    g_width = width;
    g_height = height;
    g_pending = true;
}

void ApplyPending() {
    if (!g_pending.exchange(false) || !dotd::gfx::IsReady()) return;
    if (dotd::platform::coop::IsActive()) {
        DOTD_LOG("[spyro port] screen: not in online co-op (both PCs keep 1280x720)");
        return;
    }
    const int width = g_width.load(), height = g_height.load();
    const dotd::gfx::ScreenSize size = dotd::gfx::ScreenSizeFor(width, height);
    const int oldWidth = dotd::gfx::InternalWidth(), oldHeight = dotd::gfx::InternalHeight();
    if (size.gameWidth == oldWidth && size.gameHeight == oldHeight) {
        if (!dotd::gfx::SetPixelSize(width, height)) return;
    } else {
        if (!dotd::gfx::SetScreenSize(size)) return;
        CameraContext* context = Engine_GetCameraContext();
        if (context != nullptr) {
            // RecreateFrameBuffers makes these two again without destroying the old ones (on the PS3 it only ran once,
            // at the start).
            if (context->m_unk18 != nullptr) {
                RwRasterDestroy(context->m_unk18);
                context->m_unk18 = nullptr;
            }
            if (context->m_pSceneColorRaster != nullptr) {
                RwRasterDestroy(context->m_pSceneColorRaster);
                context->m_pSceneColorRaster = nullptr;
            }
            // The config's size is what the refresh compares the rasters with (it reads the video mode again itself).
            if (context->m_pConfig != nullptr) {
                context->m_pConfig->width = size.gameWidth;
                context->m_pConfig->height = size.gameHeight;
            }
            context->RefreshFrameBuffersIfResized();
        }
        // The videos (the main menu's background, the loading screens, the cut scenes) are placed in pixels of the
        // frame buffer through the viewport size the video renderer keeps from its start (CVideoManager InitRenderer):
        // given the new one, as InitRenderer does.
        PS3Video_CreateShader(static_cast<uint32_t>(size.gameWidth), static_cast<uint32_t>(size.gameHeight));
    }
    dotd::platform::sdl::FitWindowToPicture(size.pixelWidth, size.pixelHeight);
    DOTD_LOG("[spyro port] screen: %dx%d pixels, the game's frame buffer %dx%d (was %dx%d)", size.pixelWidth,
             size.pixelHeight, size.gameWidth, size.gameHeight, oldWidth, oldHeight);
}

}  // namespace spyro_port::screen
