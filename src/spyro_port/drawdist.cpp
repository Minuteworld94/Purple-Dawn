// [spyro port] Draw distance (drawdist.h).
#include "spyro_port/drawdist.h"

#include <cfloat>

#include "platform/config.h"

namespace spyro_port::drawdist {
namespace {
constexpr float kMaxFar = 20000.0f;           // the near camera's far plane with Max (the levels are far smaller)
constexpr float kEffectFadeStartSq = 5.0f * 5.0f;  // spawn records fading from closer than this are effects (light rays)
constexpr float kFogEndScale = 4.0f;
}  // namespace

bool Max() { return dotd::platform::GetConfig().drawDistanceMax; }

float ObjectLimitSquared(float original) { return Max() ? FLT_MAX : original; }

bool SpawnPoolKeepsFade(float nearSquared) { return !Max() || nearSquared < kEffectFadeStartSq; }

bool SphereZonesHold() { return Max(); }

float MainFarPlane(float original) { return Max() && original < kMaxFar ? kMaxFar : original; }

float FogEnd(float start, float end) {
    if (!Max() || !(end > start)) return end;
    return start + (end - start) * kFogEndScale;
}

}  // namespace spyro_port::drawdist
