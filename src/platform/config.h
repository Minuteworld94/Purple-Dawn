// config.h - user settings for the platform layer.
// Read from dotd.ini (current directory, then next to the executable); command-line options override.
// The game data path is never part of the repository: the user points --usrdir at their own copy of
// PS3_GAME/USRDIR, which is only ever read.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace dotd::platform {

struct Config {
    std::string usrdir;       // local copy of the disc's PS3_GAME/USRDIR (read-only)
    std::string saveDir;      // where saves will go (later); empty = SDL pref path
    int language = 1;         // CELL_SYSUTIL_SYSTEMPARAM_ID_LANG: 1 = English (US)
    int enterButton = 1;      // CELL_SYSUTIL_SYSTEMPARAM_ID_ENTER_BUTTON_ASSIGN: 1 = cross, 0 = circle
    int padRumble = 1;        // CELL_SYSUTIL_SYSTEMPARAM_ID_PAD_RUMBLE
    int windowWidth = 1280;
    int windowHeight = 720;
    // window_width / window_height in dotd.ini or --window WxH: the window's size was given. Without it the window
    // takes the render resolution's size (made smaller to fit the display).
    bool windowSizeSet = false;
    // --resolution WxH / resolution = WxH: the pixels the game is rendered at (0 x 0 = the PS3's 1280x720). The game
    // itself keeps seeing 1280x720 for any picture of 16:9 (its logic and layout are the original's; only the pixel
    // count changes); another aspect is shown as the original would on a frame buffer of that aspect: 720 rows and the
    // width of the aspect (platform/gfx/device.h ScreenSizeFor). The window shows the picture letterboxed.
    int renderWidth = 0;
    int renderHeight = 0;
    // fullscreen = 1 / --fullscreen: start full screen; --windowed: start in a window whatever dotd.ini says.
    // F11 (or Alt+Enter) switches it while the game runs, Shift+F11 switches the kind.
    bool fullscreen = false;
    // fullscreen_mode = borderless | exclusive, --fullscreen-mode KIND (or --fullscreen KIND, which also starts full
    // screen): the kind of full screen. Borderless (the default): a window covering the display in the desktop's mode;
    // other windows, overlays and notifications can show over it and Alt+Tab is instant. Exclusive: SDL's display
    // mode full screen: the display is set to the render resolution's mode when it has one (--resolution), the
    // desktop's mode otherwise; the window stays on top of everything and is minimised when it loses the focus.
    bool exclusiveFullscreen = false;
    // Anti-aliasing (platform/gfx/device.h SetAntialiasing; the original has none, the default here neither):
    // msaa = N / --msaa N: multisampling with N samples (2, 4, 8, 16; brought down to what the driver has);
    // fxaa = 1 / --fxaa [0|1]: FXAA on the 3D picture (not on the HUD). DOTD_MSAA / DOTD_FXAA set them too (tests).
    // F3 steps MSAA through off / 2x / 4x / 8x / 16x while the game runs, Shift+F3 switches FXAA.
    int msaa = 0;
    bool fxaa = false;
    // alpha_to_coverage = 0 / --alpha-to-coverage 0 (DOTD_ALPHA_TO_COVERAGE=0): the cut-out textures (leaves, grass)
    // keep the alpha test's hard edges under MSAA. On by default (it does nothing without MSAA); Ctrl+F3 switches it.
    bool alphaToCoverage = true;
    bool vsync = true;
    bool hiddenWindow = false;  // the window is created hidden (offscreen rendering for tests and screenshots)
    int frameRate = 60;       // game frames per second (the PS3 runs at 60); 0 = uncapped (experiments only)
    // --fps N / fps = N: run at N frames per second with the 60 Hz timing calculation (platform/fps.h), so the
    // menu animations, physics and the other per-update systems keep their 60 fps speed. N is the target display
    // frame rate and replaces frame_rate; 0 = no cap (with vsync on: the display's refresh; with --novsync: as fast
    // as the machine goes). 60 (the default) = off: the original timing, bit-identical. When N is not a divisor of
    // the display's refresh the pacer runs by timer with vsync off (tearing is possible; a variable-refresh display
    // avoids it).
    int fps = 60;
    // --show-fps [0|1] / show_fps = 1: the presented frame rate in the top right corner of the picture, drawn with
    // the game's own debug text (CManager2d.cpp, DrawFpsCounter). Off by default natively, on in the web build
    // (?show-fps=0 turns it off).
    bool showFps = false;
    // --shader-prebuild [0|1] / shader_prebuild = 0: every shader program the game can ask for (the original's compiled
    // shader cache Shader/ps3/shfct.bin and the variant list) built from the start: translated on worker threads and
    // compiled by the driver beside the front end, the rest waited for on the first level's loading screen; the driver's
    // own shader cache makes later runs take seconds (platform/gfx/cg_program.h). On by default (dotd.exe only).
    bool shaderPrebuild = true;
    // dotd.ini key_<action> = Key[, Key...]: the keyboard pad's keys for a button or stick direction (SDL key names:
    // X, Return, Space, PageDown, Keypad 0, ...; the actions and their defaults are sdl/app.cpp kKeyActions). The
    // launcher's Controls dialog writes them. In dotd.ini order: action (without "key_"), keys.
    std::vector<std::pair<std::string, std::string>> keyBindings;

    // [spyro port] PC Settings (src/spyro_port; the game's Options screens open them with SELECT, and they are saved
    // here in dotd.ini). Every default is the PS3 game as it was.
    // button_prompts = ps3 | xbox360 | claude (0 | 1 | 2): the button pictures of the menus, the tutorials and the QTEs;
    // xbox360 the 360 game's own, read from the player's 360 game (spyro_port/button_prompts.h), claude look-alikes.
    int buttonPrompts = 0;
    // save_screen = ps3 | xbox360: ps3 saves at once (the PS3's own system list is not there on PC); xbox360 the Xbox 360
    // game's screens (the question, the five slots, overwrite / delete, "Saving") at a save and at Load game
    // (spyro_port/save_screen.h).
    int saveScreen = 0;
    // lockon_camera = 0 | 1: R3 locks the camera onto the nearest enemy in a fight (R3 again lets go).
    bool lockOnCamera = false;
    // draw_distance = original | max: max keeps far things drawn instead of hiding them at the game's distances.
    bool drawDistanceMax = false;
    // bloom = 1 | 0: the glow around bright things (the HDR effect). motion_blur = 1 | 0: the blur of fast moves.
    bool bloom = true;
    bool motionBlur = true;

    // 2-player online P2P co-op (deterministic lockstep over UDP + UPnP auto-forwarding; platform/net/coop_session.h).
    // Activated only by command-line --coop-host / --coop-join so launching dotd.exe directly stays vanilla.
    enum class CoopMode : unsigned char { kOff = 0, kHost = 1, kJoin = 2 };
    enum class CoopFpsMode : unsigned char {
        kLock60 = 0,      // Strict PS3 60 Hz lockstep (fps::Unlocked = false)
        kLock30 = 1,      // Strict 30 Hz lockstep (for weak PCs / high ping)
        kDynamic60 = 2,   // Best fit: 30 / 60 Hz (starts 60)
        kDynamic120 = 3,  // Best fit: 30 / 60 / 120 Hz (starts 60)
        kDynamic240 = 4,  // Best fit: 30 / 60 / 120 / 240 Hz (starts 60; 240 gated on LAN/low ping)
    };
    CoopMode coopMode = CoopMode::kOff;
    CoopFpsMode coopFpsMode = CoopFpsMode::kDynamic240;
    bool coopUseRoom = false;      // true = WebRTC DataChannel via Room Code; false = Direct UDP / UPnP
    std::string coopRoomCode;      // --coop-join-room CODE (or optional custom code for --coop-host-room)
    std::string coopSignalUrl;     // --coop-signal URL (dotd.ini: coop_signal_url; Cloudflare signaling endpoint)
    std::string coopAddress;       // --coop-join IP[:PORT] (or saved launcher default coop_host_addr)
    int coopPort = 7777;           // --coop-host PORT or port parsed from --coop-join (dotd.ini: coop_port)
    int coopDelay = 3;             // --coop-delay N (1..8 frames at 60 Hz; dotd.ini: coop_delay)
    int coopTimeoutSec = 60;       // --coop-timeout N (handshake wait timeout in seconds)
    bool coopNoUpnp = false;       // --coop-no-upnp (skip automatic router UPnP mapping)
    std::string coopDesyncDir;     // --coop-desync-dump PATH (optional folder for desync diagnostics)
};

// Loads dotd.ini and applies argv options (--usrdir PATH, --lang N, --fullscreen [KIND], --fullscreen-mode KIND,
// --windowed, --msaa N, --fxaa [0|1], --novsync, --frame-rate N, --fps N, --resolution WxH, --window WxH).
// Every word of the command line is checked against dotd's options (config.cpp kOptions, main.cpp's included): an
// unknown option, a word that is not one, a missing or malformed value gets a warning in the log ("config: WARNING:")
// and is ignored; main.cpp reads its own options itself. Returns true.
bool LoadConfig(int argc, char** argv, Config& out);

// The configuration in use (set by LoadConfig).
const Config& GetConfig();
Config& MutableConfig();

// [spyro port] The dotd.ini LoadConfig read ("dotd.ini" in the working directory, else next to the executable; empty
// when there was none: then saving makes "dotd.ini" in the working directory).
const std::string& ConfigIniPath();
// [spyro port] Sets keys in that dotd.ini, keeping every other line and comment (as the launcher's Write-IniValues): an
// existing "key = ..." line is replaced, else the line goes under its commented example ("# key = ..."), else at the
// end. Written to a temporary file first, then moved over the old one. False when it could not be written.
bool SaveIniValues(const std::vector<std::pair<std::string, std::string>>& values);

}  // namespace dotd::platform
