// [spyro port] Lock-on camera (lockon.h). The recomp's constants and easing; the game objects are the decomp's own
// classes here instead of guest memory offsets:
//   the camera service CKSrvCamera: m_v3FocusPos = the followed hero's position, m_v3RealPos / m_v3RealTarget / the
//     m_v3RealAxis* = the pose the camera node and everything else take this frame, m_v3HeadingDir = the direction
//     Spyro's left stick is read against (CKSrvCamera_GetViewDirection);
//   the enemy group's active list (IKGrpEnemy::m_apActiveEnemies, kept by IKHkEnemy::Activate / Deactivate), each a
//     CKHkS08Enemy: m_v3Position (its feet), m_mainState (0 = still spawning in, 21 = dying).
// Y is up. The camera's "right" axis is up x at (CSGMovable::LookAtPoint), which points to the screen's left.
#include "spyro_port/lockon.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>

#include "Spyro2008/hooks/CKHkS08Enemy.h"
#include "Spyro2008/hooks/CKHkS08EnemyShared.h"
#include "k2000/cameras/CKSrvCamera.h"
#include "k2000/misc/Engine.h"
#include "k2000/misc/IKGrpEnemy.h"
#include "platform/config.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"
#include "spyro_port/spyro_port.h"

namespace spyro_port::lockon {
namespace {

struct Vec3 {
    float x, y, z;
};
Vec3 From(const CVector3& v) { return {v.x, v.y, v.z}; }
void To(CVector3& out, const Vec3& v) {
    out.x = v.x;
    out.y = v.y;
    out.z = v.z;
}
bool Sane(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < 1e5f && std::fabs(v.y) < 1e5f &&
           std::fabs(v.z) < 1e5f;
}
float Dist(const Vec3& a, const Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
Vec3 Normalize(const Vec3& v) {
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-6f ? Vec3{v.x / l, v.y / l, v.z / l} : Vec3{0, 0, 1};
}
float WrapAngle(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}

constexpr float kPickRange = 60.0f;      // lock only onto enemies this close to Spyro
constexpr float kReleaseRange = 100.0f;  // and let go beyond this
constexpr float kMarkerHeight = 1.0f;    // the marker this far above the enemy's feet
constexpr uint8_t kStateSpawn = 0, kStateDying = 21, kStateNone = 0xff;

// Game thread (the camera update).
const CKHkS08Enemy* g_target = nullptr;
float g_yaw = 0.0f, g_want = 0.0f, g_weight = 0.0f;
// The pad filter's R3 press (the time of the last press, ms; 0: none waiting) - read by the camera update.
std::atomic<int64_t> g_pressMs{0};
bool g_r3Down = false;
// The marker (the overlay reads it while drawing).
std::atomic<bool> g_markerOn{false};
std::atomic<float> g_markerX{0}, g_markerY{0}, g_markerZ{0};
std::atomic<int64_t> g_markerMs{0};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Allowed() { return dotd::platform::GetConfig().lockOnCamera && !dotd::platform::coop::IsActive(); }

IKGrpEnemy* Group() {
    if (g_pEngine == nullptr || g_pEngine->m_gameManager == nullptr) return nullptr;
    return enemy::EnemyGroup();
}

// The enemy, when it is still on the active list (only then is it touched: the list is what keeps it alive).
const CKHkS08Enemy* Active(IKGrpEnemy* group, const CKHkS08Enemy* enemy) {
    if (group == nullptr || enemy == nullptr) return nullptr;
    const uint32_t count = std::min<uint32_t>(group->m_ui32NbActiveEnemies, 50);
    for (uint32_t i = 0; i < count; ++i) {
        if (group->m_apActiveEnemies[i] == enemy) return enemy;
    }
    return nullptr;
}

bool Lockable(const CKHkS08Enemy* e) {
    const uint8_t s = e->m_mainState;
    return s != kStateSpawn && s != kStateDying && s != kStateNone && Sane(From(e->m_v3Position));
}

// The nearest lockable enemy within kPickRange of the hero.
const CKHkS08Enemy* Pick(IKGrpEnemy* group, const Vec3& hero) {
    if (group == nullptr) return nullptr;
    const CKHkS08Enemy* best = nullptr;
    float bestDistance = kPickRange;
    const uint32_t count = std::min<uint32_t>(group->m_ui32NbActiveEnemies, 50);
    for (uint32_t i = 0; i < count; ++i) {
        const auto* e = static_cast<const CKHkS08Enemy*>(group->m_apActiveEnemies[i]);
        if (e == nullptr || !Lockable(e)) continue;
        const float d = Dist(From(e->m_v3Position), hero);
        if (d < bestDistance) {
            bestDistance = d;
            best = e;
        }
    }
    return best;
}
}  // namespace

void FilterPad(int port, uint16_t words[24]) {
    if (port != 0) return;
    if (!Allowed()) {
        g_r3Down = false;
        return;
    }
    uint16_t& digital1 = words[2];  // CELL_PAD_BTN_OFFSET_DIGITAL1
    const bool r3 = (digital1 & 0x0004u) != 0;  // CELL_PAD_CTRL_R3
    if (r3 && !g_r3Down) g_pressMs = NowMs();
    g_r3Down = r3;
    digital1 = static_cast<uint16_t>(digital1 & ~0x0004u);  // R3 belongs to the lock-on while it is on
}

void PressForTest() { g_pressMs = NowMs(); }
const void* Target() { return g_target; }

bool OverrideView(CKSrvCamera* camera, float frameTime) {
    EnsureInit();
    const float dt = std::clamp(frameTime, 0.0f, 0.1f);
    IKGrpEnemy* group = Group();
    const Vec3 hero = From(camera->m_v3FocusPos);
    // A cutscene or a scripted camera has the view: no lock-on (and the view goes straight back to the game's).
    const bool cinematic = camera->m_unke24 != 0 || camera->m_pScriptedCameraHandle != nullptr;
    const int64_t pressMs = g_pressMs.exchange(0);
    const bool pressed = pressMs != 0 && NowMs() - pressMs < 500;  // (a press left from a menu is stale)

    if (!Allowed() || cinematic || group == nullptr || !Sane(hero)) {
        if (g_target != nullptr) DOTD_LOG("[spyro port] lock-on: off (%s)", cinematic ? "cutscene" : "not available");
        g_target = nullptr;
        if (cinematic || !Allowed()) g_weight = 0.0f;
    } else if (pressed) {
        if (g_target != nullptr) {
            DOTD_LOG("[spyro port] lock-on: off (R3)");
            g_target = nullptr;
        } else if ((g_target = Pick(group, hero)) != nullptr) {
            DOTD_LOG("[spyro port] lock-on: on, enemy %p %.1f units away", static_cast<const void*>(g_target),
                     Dist(From(g_target->m_v3Position), hero));
        } else {
            DOTD_LOG("[spyro port] lock-on: R3, but no enemy within %.0f units", kPickRange);
        }
    }
    if (g_target != nullptr) {
        const char* why = nullptr;
        if (Active(group, g_target) == nullptr) why = "the enemy is gone";
        else if (!Lockable(g_target)) why = "the enemy is dying";
        else if (Dist(From(g_target->m_v3Position), hero) > kReleaseRange) why = "the enemy is too far away";
        if (why != nullptr) {
            DOTD_LOG("[spyro port] lock-on: off (%s)", why);
            g_target = nullptr;
        }
    }
    const bool locked = g_target != nullptr;
    static Vec3 s_target{};
    if (locked) s_target = From(g_target->m_v3Position);

    if (!locked && g_weight <= 0.0f) {
        g_markerOn = false;
        return false;
    }
    const Vec3 eye = From(camera->m_v3RealPos), look = From(camera->m_v3RealTarget);
    if (!Sane(eye) || !Sane(look)) {
        g_markerOn = false;
        return false;
    }
    const float gameYaw = std::atan2(eye.x - hero.x, eye.z - hero.z);  // the direction hero -> eye
    if (locked) {
        if (g_weight <= 0.0f) g_yaw = g_want = gameYaw;
        // The eye on the far side of Spyro from the enemy. In melee range the direction flips as Spyro dodges around
        // it, so it is only followed while the enemy is a few units away.
        const float tx = s_target.x - hero.x, tz = s_target.z - hero.z;
        if (tx * tx + tz * tz > 3.5f * 3.5f || g_weight <= 0.0f) g_want = std::atan2(-tx, -tz);
        const float step = WrapAngle(g_want - g_yaw) * std::min(1.0f, dt * 4.0f);
        const float maxStep = 3.5f * dt;  // at most ~200 degrees a second
        g_yaw = WrapAngle(g_yaw + std::clamp(step, -maxStep, maxStep));
    }
    g_weight = std::clamp(g_weight + (locked ? dt : -dt) / 0.35f, 0.0f, 1.0f);
    const float w = g_weight * g_weight * (3.0f - 2.0f * g_weight);  // smoothstep
    const float delta = WrapAngle(g_yaw - gameYaw) * w;

    // The eye and the look-at point turned around Spyro by delta, then the look-at point pulled toward the enemy.
    const float c = std::cos(delta), s = std::sin(delta);
    auto rotate = [&](const Vec3& p) {
        const float x = p.x - hero.x, z = p.z - hero.z;
        return Vec3{hero.x + x * c + z * s, p.y, hero.z - x * s + z * c};
    };
    const Vec3 newEye = rotate(eye);
    Vec3 newLook = rotate(look);
    const float pull = 0.35f * w;
    newLook.x += (s_target.x - newLook.x) * pull;
    newLook.z += (s_target.z - newLook.z) * pull;

    // The axes as LookAtPoint makes them with the world's up: right = up x at, up = at x right.
    const Vec3 f = Normalize({newLook.x - newEye.x, newLook.y - newEye.y, newLook.z - newEye.z});
    const Vec3 r = Normalize({f.z, 0.0f, -f.x});
    const Vec3 u{f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x};
    To(camera->m_v3RealPos, newEye);
    To(camera->m_v3RealTarget, newLook);
    To(camera->m_v3RealAxisX, r);
    To(camera->m_v3RealAxisY, u);
    To(camera->m_v3RealAxisZ, f);
    // Spyro's controls follow the view: "up" on the stick keeps meaning "away from the camera".
    if (camera->m_bHeadingLocked == 0) To(camera->m_v3HeadingDir, f);

    if (locked) {
        g_markerX = s_target.x;
        g_markerY = s_target.y + kMarkerHeight;
        g_markerZ = s_target.z;
        g_markerMs = NowMs();
        g_markerOn = true;
    } else {
        g_markerOn = false;
    }
    return true;
}

bool MarkerPoint(float out[3]) {
    // Only while the camera is updating (not over a pause menu: the camera stands still there).
    if (!g_markerOn.load() || NowMs() - g_markerMs.load() > 150) return false;
    out[0] = g_markerX.load();
    out[1] = g_markerY.load();
    out[2] = g_markerZ.load();
    return true;
}

}  // namespace spyro_port::lockon
