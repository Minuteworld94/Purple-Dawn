// [spyro port] level_ahead.cpp - see level_ahead.h.
#include "spyro_port/level_ahead.h"

#include <chrono>
#include <cstdlib>
#include <cstring>

#include "Renderware/rpworld/RpAtomicPSGL.h"
#include "platform/gfx/device.h"
#include "platform/gfx/raster.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"

namespace spyro_port::ahead {
namespace {

// Per loading frame (the loading frame itself is about 6 ms, its 5 ms sleep included). Not more: the driver takes the
// uploads on its own thread, and a bigger slice made one CreateTexture wait for it (a 27 ms frame with 7 ms).
constexpr double kSliceMs = 4.0;

bool g_started = false;
int g_frames = 0;
int g_textures = 0;
int g_meshes = 0;
std::chrono::steady_clock::time_point g_start;

bool Enabled() {
    const char* env = std::getenv("DOTD_LEVEL_AHEAD");
    return env == nullptr || std::strcmp(env, "0") != 0;
}

}  // namespace

void BeginLevel() {
    dotd::gfx::BeginFreshTextures();
    RpAtomicPSGL_BeginFreshGeometries();
    g_started = false;
    g_frames = g_textures = g_meshes = 0;
}

bool Step() {
    if (!dotd::gfx::IsReady() || !Enabled()) return true;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point now = Clock::now();
    if (!g_started) {
        g_started = true;
        g_start = now;
    }
    ++g_frames;
    const Clock::time_point deadline =
        dotd::platform::coop::IsActive()
            ? Clock::time_point::max()
            : now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(kSliceMs));
    const bool done = dotd::gfx::MakeFreshTexturesAhead(deadline, &g_textures) &&
                      RpAtomicPSGL_InstanceFreshGeometries(deadline, &g_meshes);
    if (done && (g_textures != 0 || g_meshes != 0)) {
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - g_start).count();
        DOTD_LOG("[spyro port] level ahead: %d texture(s) and %d geometr%s made in %d loading frame(s) (%.0f ms)", g_textures,
                 g_meshes, g_meshes == 1 ? "y" : "ies", g_frames, ms);
    }
    return done;
}

}  // namespace spyro_port::ahead
