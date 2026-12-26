// [spyro port] perf_test - how long the game's frames take at the player's settings (not a ctest: it needs the game and
// draws). Run it from a folder with a copy of the player's dotd.ini (its resolution, anti-aliasing, draw distance, bloom
// and motion blur are used; vsync and the frame cap are turned off so every frame's own cost shows). The game's clock
// steps 1/60 s per frame as at 60 fps, the loads run on their threads as in dotd.exe (DOTD_ASYNC_REQUESTS), and the
// shader variant list and prebuild are on as in dotd.exe.
//   1. Boot to the main menu, a new game (the opening video skipped), the opening cinematic, the tutorial pages.
//   2. The first area: the camera turned all round, a run with jumps, a fight.
//   3. Every other level (DOTD_PERF_LEVELS="20 30 ..."; default all) loaded from its first spawn point and played for
//      DOTD_PERF_LEVEL_FRAMES frames (default 900): boxes closed, the camera turned, a run.
// Prints per part: frames, average, 99th percentile, worst, and the frames over 16.7 ms (a missed 60 Hz frame) and
// 33.3 ms; then the 20 worst frames. DOTD_GFX_STATS=<n> adds the backend's statistics (GPU time, first-use work in a
// long frame: "gfxstats hitch"). DOTD_PERF_OUT=<file> writes every frame as CSV (frame, part, mode, ms).
// DOTD_PERF_SAMPLE=<ms> (Windows): a frame running longer than <ms> has the main thread's stack sampled every
// millisecond; the report names the functions the long frames spent their time in (a RelWithDebInfo build has the
// names: its .pdb).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../c15/boot_helper.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "k2000/logic/CKGameLevel.h"
#include "k2000/logic/CKGameSpawnPoint.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/misc/Engine.h"
#include "k2000/misc/IKGameStructure.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/debug_symbols.h"
#include "platform/gfx/cg_program.h"
#include "platform/gfx/device.h"
#include "platform/sdl/app.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#include <atomic>
#include <thread>
#pragma comment(lib, "winmm.lib")

// The long frames' stacks: a thread that suspends the main thread every millisecond of a frame past the threshold and
// walks its stack (x64 unwind data: nothing allocated while it is suspended).
namespace sampler {
constexpr int kDepth = 48;
struct Sample {
    uint32_t frame;
    int depth;
    DWORD64 pc[kDepth];
};
std::vector<Sample> g_samples;
std::atomic<int64_t> g_frameStartNs{0};  // 0: between frames
std::atomic<uint32_t> g_frameIndex{0};
std::atomic<bool> g_stop{false};
HANDLE g_main = nullptr;
std::thread g_thread;
double g_afterMs = 0.0;  // 0: off

int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int Walk(CONTEXT& ctx, DWORD64* pc) {
    int n = 0;
    while (n < kDepth && ctx.Rip != 0) {
        pc[n++] = ctx.Rip;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
        if (f == nullptr) {
            ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        } else {
            PVOID handler = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, f, &ctx, &handler, &establisher, nullptr);
        }
    }
    return n;
}

void Run() {
    timeBeginPeriod(1);
    Sample s;
    while (!g_stop.load()) {
        Sleep(1);
        const int64_t start = g_frameStartNs.load();
        if (start == 0 || static_cast<double>(NowNs() - start) < g_afterMs * 1e6) continue;
        if (g_samples.size() >= 400000) continue;
        s.frame = g_frameIndex.load();
        if (SuspendThread(g_main) == static_cast<DWORD>(-1)) continue;
        CONTEXT ctx = {};
        ctx.ContextFlags = CONTEXT_FULL;
        s.depth = GetThreadContext(g_main, &ctx) ? Walk(ctx, s.pc) : 0;
        ResumeThread(g_main);
        if (s.depth > 0 && g_frameStartNs.load() == start) g_samples.push_back(s);
    }
    timeEndPeriod(1);
}

void Start() {
    const char* env = std::getenv("DOTD_PERF_SAMPLE");
    if (env == nullptr || std::atof(env) <= 0.0) return;
    g_afterMs = std::atof(env);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    g_samples.reserve(65536);
    g_thread = std::thread(Run);
    std::printf("perf_test: sampling the main thread in frames past %.1f ms\n", g_afterMs);
}

void Stop() {
    if (!g_thread.joinable()) return;
    g_stop = true;
    g_thread.join();
}

// "module!function" (the function from the pdb or the module's exports; the module alone when neither knows it).
std::string Name(DWORD64 pc) {
    static std::map<DWORD64, std::string> cache;
    auto it = cache.find(pc);
    if (it != cache.end()) return it->second;
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(pc), &module)) {
        GetModuleFileNameA(module, path, MAX_PATH);
    }
    std::string file = path;
    const size_t slash = file.find_last_of("\\/");
    if (slash != std::string::npos) file = file.substr(slash + 1);
    std::string name = dotd::platform::debugsym::FunctionName(reinterpret_cast<void*>(pc));
    std::string full = file.find(".exe") != std::string::npos ? name : file + "!" + name;
    return cache.emplace(pc, full).first->second;
}
}  // namespace sampler
#endif

namespace {
uint16_t g_d1 = 0, g_d2 = 0;
uint8_t g_lx = 0x80, g_ly = 0x80, g_rx = 0x80, g_ry = 0x80;
bool TestPad(int port, uint16_t words[24]) {
    if (port != 0) return false;
    std::memset(words, 0, 24 * sizeof(uint16_t));
    words[CELL_PAD_BTN_OFFSET_DIGITAL1] = g_d1;
    words[CELL_PAD_BTN_OFFSET_DIGITAL2] = g_d2;
    words[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X] = g_rx;
    words[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y] = g_ry;
    words[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X] = g_lx;
    words[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y] = g_ly;
    return true;
}
void Sticks(uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry) {
    g_lx = lx;
    g_ly = ly;
    g_rx = rx;
    g_ry = ry;
}
CKS08GameManager* M() { return static_cast<CKS08GameManager*>(g_pEngine->m_gameManager); }

struct Frame {
    uint32_t index;
    const char* part;
    int mode;
    double ms;
};
std::vector<Frame> g_frames;
const char* g_part = "boot";
uint32_t g_frame = 0;

void Step() {
#ifdef _WIN32
    sampler::g_frameIndex = g_frame + 1;
    sampler::g_frameStartNs = sampler::NowNs();
#endif
    const auto start = std::chrono::steady_clock::now();
    c15::RunFrame();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
#ifdef _WIN32
    sampler::g_frameStartNs = 0;
#endif
    g_frames.push_back({++g_frame, g_part, g_pCKGameLoop->m_mode, ms});
}
void Steps(int n) {
    for (int i = 0; i < n; ++i) Step();
}
void Press(uint16_t d1, uint16_t d2, int after = 20) {
    g_d1 = d1;
    g_d2 = d2;
    Steps(4);
    g_d1 = g_d2 = 0;
    Steps(after);
}
void Cross(int after = 20) { Press(0, CELL_PAD_CTRL_CROSS, after); }
bool InGame() { return g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current == 7; }

// save_screen_test's path into the game: a new game, the opening video skipped, the tutorial pages closed.
bool NewGame() {
    g_part = "main menu";
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(240);
    g_part = "new game load";
    for (int k = 0; k < 6 && g_pCKGameLoop->m_mode == 5; ++k) {
        Cross(0);
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step();
    }
    for (int i = 0; i < 3000 && !InGame(); ++i) Step();
    g_part = "opening cinematic";
    uint32_t modeEight = 0;
    for (int i = 0; i < 40000; ++i) {
        Step();
        if (g_pCKGameLoop->m_mode == 8 && modeEight == 0) modeEight = g_frame;
        if (modeEight != 0 && g_frame - modeEight == 300) Press(CELL_PAD_CTRL_START, 0, 120);
        if (modeEight != 0 && g_frame - modeEight == 428) {
            Press(CELL_PAD_CTRL_LEFT, 0, 0);
            Cross(0);
        }
        if (modeEight != 0 && g_pCKGameLoop->m_mode == 5) break;
    }
    g_part = "tutorial pages";
    for (int i = 0; i < 2000 && M()->m_interfaceState.m_ui8Current != 0x10; ++i) Step();
    Steps(60);
    for (int k = 0; k < 12 && M()->m_interfaceState.m_ui8Current == 0x10; ++k) Cross(40);
    Steps(120);
    return InGame();
}

// One part of play: the camera turned, a run with jumps, attacks (as asked), boxes closed.
void Play(const char* part, int frames, bool fight) {
    g_part = part;
    for (int i = 0; i < frames; ++i) {
        const int phase = i * 3 / std::max(1, frames);  // thirds: look round, run, run + turn
        if (phase == 0) Sticks(0x80, 0x80, 0xff, 0x80);
        else if (phase == 1) Sticks(0x80, 0x00, 0x80, 0x80);
        else Sticks(0xc0, 0x00, 0xd0, 0x80);
        if (fight) g_d2 = (i % 16) < 4 ? CELL_PAD_CTRL_SQUARE : 0;
        else g_d2 = (i % 90) < 4 ? CELL_PAD_CTRL_CROSS : 0;
        Step();
    }
    Sticks(0x80, 0x80, 0x80, 0x80);
    g_d1 = g_d2 = 0;
}

CKGameSpawnPoint* FirstSpawnPoint(int level) {
    IKGameStructure* structure = static_cast<IKGameStructure*>(M()->m_gameStructure);
    for (uint32_t i = 0; i < structure->m_vpStages.m_ui32NbUsedElt; ++i) {
        CKGameLevel* stage = structure->m_vpStages.m_pBlock[i];
        if (stage == nullptr || stage->m_i32StageIndex != level) continue;
        return stage->m_vpSpawnPoints.m_ui32NbUsedElt != 0 ? stage->m_vpSpawnPoints.m_pBlock[0] : nullptr;
    }
    return nullptr;
}

std::deque<std::string> g_partNames;  // the parts' own strings (g_part points into them; a deque does not move them)
const char* PartName(const std::string& name) {
    g_partNames.push_back(name);
    return g_partNames.back().c_str();
}

bool PlayLevel(int level, int frames) {
    CKGameSpawnPoint* spawn = FirstSpawnPoint(level);
    if (spawn == nullptr) {
        std::printf("perf: LVL%03d has no spawn point\n", level);
        return false;
    }
    g_part = PartName("LVL" + std::to_string(level) + " load");
    static_cast<IKGameStructure*>(M()->m_gameStructure)->m_pCurrentSpawnPoint = spawn;
    M()->RequestSpawnPointLevel();
    bool reached = false;
    for (int i = 0; i < 20000; ++i) {
        Step();
        if (g_pCKGameLoop->m_mode == 5 && M()->m_currentLevel == level) {
            reached = true;
            break;
        }
    }
    if (!reached) {
        std::printf("perf: LVL%03d not reached (mode %d, level %d)\n", level, g_pCKGameLoop->m_mode, M()->m_currentLevel);
        return false;
    }
    // A cinematic may open the level: Cross now and then closes boxes; it is measured either way.
    Play(PartName("LVL" + std::to_string(level) + " play"), frames, false);
    return true;
}

#ifdef _WIN32
// The sampled long frames: per frame its 3 commonest stacks; over all of them, the functions with the most samples (a
// function counted once per sample however often it is on the stack).
void ReportSamples() {
    sampler::Stop();
    if (sampler::g_samples.empty()) return;
    std::map<uint32_t, const Frame*> frames;
    for (const Frame& f : g_frames) frames[f.index] = &f;
    auto chain = [](const sampler::Sample& s, int max) {
        std::vector<std::string> names;
        for (int i = 0; i < s.depth && static_cast<int>(names.size()) < max; ++i) {
            std::string n = sampler::Name(s.pc[i]);
            if (n.find("c15::RunFrame") != std::string::npos) break;
            if (names.empty() || names.back() != n) names.push_back(n);
        }
        return names;
    };
    std::map<uint32_t, std::vector<const sampler::Sample*>> byFrame;
    for (const sampler::Sample& s : sampler::g_samples) byFrame[s.frame].push_back(&s);
    std::map<std::string, std::map<std::string, int>> inclusive;  // part kind -> function -> samples
    std::map<std::string, int> totals;
    std::printf("perf: sampled long frames (%zu samples)\n", sampler::g_samples.size());
    for (const auto& entry : byFrame) {
        const auto found = frames.find(entry.first);
        const char* part = found != frames.end() ? found->second->part : "?";
        const double ms = found != frames.end() ? found->second->ms : 0.0;
        std::string kind = part;
        if (kind.find(" load") != std::string::npos) kind = "level loads";
        else if (kind.find(" play") != std::string::npos || kind.find("LVL010") != std::string::npos) kind = "play";
        totals[kind] += static_cast<int>(entry.second.size());
        std::map<std::vector<std::string>, int> stacks;
        for (const sampler::Sample* s : entry.second) {
            ++stacks[chain(*s, 10)];
            std::vector<std::string> seen;
            for (const std::string& n : chain(*s, 40)) {
                if (std::find(seen.begin(), seen.end(), n) != seen.end()) continue;
                seen.push_back(n);
                ++inclusive[kind][n];
            }
        }
        if (ms < 1000.0 / 60.0) continue;
        std::printf("perf: frame %u (%s) %.1f ms, %zu samples:\n", entry.first, part, ms, entry.second.size());
        std::vector<std::pair<int, std::vector<std::string>>> sorted;
        for (const auto& st : stacks) sorted.push_back({st.second, st.first});
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < sorted.size() && i < 3; ++i) {
            std::printf("perf:   %3d x", sorted[i].first);
            for (const std::string& n : sorted[i].second) std::printf(" < %s", n.c_str());
            std::printf("\n");
        }
    }
    for (const auto& kind : inclusive) {
        std::vector<std::pair<int, std::string>> sorted;
        for (const auto& f : kind.second) sorted.push_back({f.second, f.first});
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::printf("perf: where the long frames of \"%s\" went (%d samples):\n", kind.first.c_str(), totals[kind.first]);
        for (size_t i = 0; i < sorted.size() && i < 45; ++i) {
            std::printf("perf:   %5d %5.1f%%  %s\n", sorted[i].first, 100.0 * sorted[i].first / totals[kind.first],
                        sorted[i].second.c_str());
        }
    }
}
#endif

void Report() {
    // Parts in order of their first frame.
    std::vector<const char*> order;
    std::map<const char*, std::vector<double>> byPart;
    for (const Frame& f : g_frames) {
        if (byPart.find(f.part) == byPart.end()) order.push_back(f.part);
        byPart[f.part].push_back(f.ms);
    }
    std::printf("perf: %-22s %7s %8s %8s %8s %8s %8s\n", "part", "frames", "avg ms", "p99 ms", "max ms", ">16.7", ">33.3");
    for (const char* part : order) {
        std::vector<double> v = byPart[part];
        double sum = 0;
        int over16 = 0, over33 = 0;
        for (double ms : v) {
            sum += ms;
            over16 += ms > 1000.0 / 60.0;
            over33 += ms > 1000.0 / 30.0;
        }
        std::sort(v.begin(), v.end());
        const double p99 = v[std::min(v.size() - 1, static_cast<size_t>(v.size() * 0.99))];
        std::printf("perf: %-22s %7zu %8.2f %8.2f %8.2f %8d %8d\n", part, v.size(), sum / v.size(), p99, v.back(), over16, over33);
    }
    std::vector<Frame> worst = g_frames;
    std::sort(worst.begin(), worst.end(), [](const Frame& a, const Frame& b) { return a.ms > b.ms; });
    std::printf("perf: the 20 worst frames:\n");
    for (size_t i = 0; i < worst.size() && i < 20; ++i) {
        std::printf("perf:   frame %6u  %-22s mode %d  %8.2f ms\n", worst[i].index, worst[i].part, worst[i].mode, worst[i].ms);
    }
#ifdef _WIN32
    ReportSamples();
#endif
    if (const char* out = std::getenv("DOTD_PERF_OUT")) {
        if (std::FILE* f = std::fopen(out, "w")) {
            std::fprintf(f, "frame,part,mode,ms\n");
            for (const Frame& fr : g_frames) std::fprintf(f, "%u,%s,%d,%.3f\n", fr.index, fr.part, fr.mode, fr.ms);
            std::fclose(f);
        }
    }
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    dotd::platform::SetPadSource(&TestPad);
    dotd::platform::Config& config = dotd::platform::MutableConfig();
    dotd::platform::LoadConfig(0, nullptr, config);
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    std::printf("perf_test: dotd.ini %s: %dx%d, MSAA %d, FXAA %d, draw distance %s, bloom %d, motion blur %d\n",
                dotd::platform::ConfigIniPath().c_str(), config.renderWidth, config.renderHeight, config.msaa,
                config.fxaa ? 1 : 0, config.drawDistanceMax ? "max" : "original", config.bloom ? 1 : 0,
                config.motionBlur ? 1 : 0);
    const dotd::gfx::ScreenSize screen = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
    dotd::gfx::ConfigureScreen(screen);
    if (!(dotd::platform::sdl::Init(config) && dotd::gfx::Init(screen.gameWidth, screen.gameHeight))) {
        std::printf("perf_test: no OpenGL 3.3 device\n");
        return 77;
    }
    dotd::gfx::cg::EnableVariantList(nullptr);
    dotd::gfx::cg::EnablePrebuild(config.shaderPrebuild);
#ifdef _WIN32
    sampler::Start();
#endif
    if (!c15::BootToFrontEnd()) return 77;
    // BootToFrontEnd read dotd.ini again: the test's own pacing back.
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    std::printf("perf_test: rendering %dx%d pixels (the game's frame buffer %dx%d), %s\n", dotd::gfx::PixelWidth(),
                dotd::gfx::PixelHeight(), dotd::gfx::InternalWidth(), dotd::gfx::InternalHeight(),
                dotd::gfx::AntialiasingName());
    if (!NewGame()) std::printf("perf: the new game did not reach the game (measuring what ran)\n");
    if (InGame()) {
        Play("LVL010 look-run", 900, false);
        Play("LVL010 fight", 600, true);
    }
    std::vector<int> levels = {20, 30, 40, 50, 60, 80, 90, 100, 110, 120};
    if (const char* list = std::getenv("DOTD_PERF_LEVELS")) {
        levels.clear();
        std::istringstream in(list);
        for (int level; in >> level;) levels.push_back(level);
    }
    int levelFrames = 900;
    if (const char* n = std::getenv("DOTD_PERF_LEVEL_FRAMES")) levelFrames = std::max(60, std::atoi(n));
    for (int level : levels) {
        if (!PlayLevel(level, levelFrames)) break;
    }
    Report();
    std::fflush(stdout);
    std::_Exit(0);  // (the engine's load threads are still running)
}
