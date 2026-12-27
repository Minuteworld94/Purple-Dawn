// [spyro port] Pads coming and going, with SDL's virtual pads (the machine's own pads are hidden from SDL here):
//   - a pad plugged in before the start takes one port (SDL lists it at start-up and also sends an "added" event for it;
//     it used to take ports 0 and 1, and once unplugged port 0 kept the closed copy: the pad never played again);
//   - its input is read while the window is not focused (the test's window is hidden, so never focused);
//   - unplugged and plugged in again, it plays again; the other pads keep their ports meanwhile;
//   - with one player any pad plays (port 0 reads them all) and rumbles the pad last played; with two, pad 1 and pad 2;
//   - the PS3 pad layer (cellPadGetInfo2 / cellPadGetData) sees ports come and go.
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>

#include "platform/cell/cell_errors.h"
#include "platform/cell/pad.h"
#include "platform/config.h"
#include "platform/sdl/app.h"

namespace sdl = dotd::platform::sdl;

namespace {
int g_failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

struct VirtualPad {
    SDL_JoystickID id = 0;
    SDL_Joystick* joystick = nullptr;
    int rumbles = 0;  // rumble requests with a motor on
};

bool SDLCALL OnRumble(void* userdata, Uint16 low, Uint16 high) {
    if (low != 0 || high != 0) ++static_cast<VirtualPad*>(userdata)->rumbles;
    return true;
}

void Attach(VirtualPad* pad, const char* name) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;      // in SDL_GamepadAxis order
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;  // in SDL_GamepadButton order
    desc.name = name;
    desc.userdata = pad;
    desc.Rumble = &OnRumble;
    pad->rumbles = 0;
    pad->id = SDL_AttachVirtualJoystick(&desc);
    pad->joystick = pad->id != 0 ? SDL_OpenJoystick(pad->id) : nullptr;
    if (pad->joystick == nullptr) {
        std::printf("FAIL: virtual pad '%s': %s\n", name, SDL_GetError());
        ++g_failures;
    }
}

void Detach(VirtualPad* pad) {
    if (pad->id == 0) return;
    SDL_DetachVirtualJoystick(pad->id);
    if (pad->joystick != nullptr) SDL_CloseJoystick(pad->joystick);
    pad->joystick = nullptr;
    pad->id = 0;
}

void Press(VirtualPad* pad, SDL_GamepadButton button, bool down) {
    if (pad->joystick != nullptr) SDL_SetJoystickVirtualButton(pad->joystick, button, down);
}

void Stick(VirtualPad* pad, SDL_GamepadAxis axis, Sint16 value) {
    if (pad->joystick != nullptr) SDL_SetJoystickVirtualAxis(pad->joystick, axis, value);
}

// A few event pumps, as the game's frames do: the added / removed events, and the virtual pads' new state.
void Pump() {
    for (int i = 0; i < 3; ++i) {
        sdl::PumpEvents();
        SDL_Delay(2);
    }
}

bool Present(int port) {
    uint16_t w[24];
    return sdl::ReadPad(port, w);
}

bool Cross(int port) {  // the DS3's cross: digital word 2 (button[3]) bit 0x40
    uint16_t w[24];
    return sdl::ReadPad(port, w) && (w[3] & 0x40) != 0;
}
}  // namespace

int main() {
    // Only the test's virtual pads: the machine's own pads are hidden from SDL.
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
    if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK)) {
        std::printf("FAIL: SDL joystick init: %s\n", SDL_GetError());
        return 1;
    }
    VirtualPad a, b, c;
    Attach(&a, "pad A");  // plugged in before the game starts

    dotd::platform::Config cfg;
    cfg.hiddenWindow = true;
    cfg.windowWidth = 320;
    cfg.windowHeight = 180;
    cfg.vsync = false;
    if (!sdl::Init(cfg)) {
        std::printf("FAIL: sdl::Init\n");
        return 1;
    }
    Pump();

    std::printf("1. a pad plugged in before the start takes one port\n");
    CHECK(sdl::PhysicalGamepadCount() == 1);
    CHECK(Present(0));
    CHECK(!Present(1));

    std::printf("2. its buttons are read while the window is not focused\n");
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Pump();
    CHECK(Cross(0));
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Pump();
    CHECK(!Cross(0));

    std::printf("3. unplugged: no pad; port 0 stays (the keyboard)\n");
    Detach(&a);
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 0);
    CHECK(Present(0));
    CHECK(!Cross(0));
    CHECK(!Present(1));

    std::printf("4. plugged in again: it plays on port 0 again\n");
    Attach(&a, "pad A");
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 1);
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Pump();
    CHECK(Cross(0));
    CHECK(!Present(1));
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Pump();

    std::printf("5. a second pad takes port 1; with one player either pad plays\n");
    Attach(&b, "pad B");
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 2);
    CHECK(Present(1));
    Press(&b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Pump();
    CHECK(Cross(0));
    CHECK(Cross(1));
    Stick(&b, SDL_GAMEPAD_AXIS_LEFTX, 32767);
    Pump();
    {
        uint16_t w[24];
        CHECK(sdl::ReadPad(0, w));
        CHECK(w[6] == 255);  // left stick x: full right
        CHECK(w[7] == 128);  // left stick y: centred
    }
    sdl::Rumble(0, 0, 200);  // the pad last played: B
    CHECK(b.rumbles == 1);
    CHECK(a.rumbles == 0);
    Press(&b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Stick(&b, SDL_GAMEPAD_AXIS_LEFTX, 0);
    Press(&a, SDL_GAMEPAD_BUTTON_EAST, true);
    Pump();
    sdl::Rumble(0, 0, 150);  // now A (another strength: SDL skips a request that repeats the last one)
    CHECK(a.rumbles == 1);
    CHECK(b.rumbles == 1);
    Press(&a, SDL_GAMEPAD_BUTTON_EAST, false);
    Pump();

    std::printf("6. two players: pad 1 is player 1, pad 2 player 2\n");
    sdl::SetOnePlayer(false);
    Press(&b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Pump();
    CHECK(!Cross(0));
    CHECK(Cross(1));
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Pump();
    CHECK(Cross(0));
    Press(&a, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Pump();
    sdl::Rumble(1, 0, 100);
    CHECK(b.rumbles == 2);
    CHECK(a.rumbles == 1);

    std::printf("7. player 1's pad unplugged: player 2's keeps port 1; a new pad takes port 0\n");
    Detach(&a);
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 1);
    CHECK(Present(1));
    CHECK(Cross(1));
    CHECK(!Cross(0));
    Attach(&c, "pad C");
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 2);
    Press(&c, SDL_GAMEPAD_BUTTON_SOUTH, true);
    Press(&b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Pump();
    CHECK(Cross(0));
    CHECK(!Cross(1));
    Press(&c, SDL_GAMEPAD_BUTTON_SOUTH, false);
    Pump();

    std::printf("8. the PS3 pad layer: ports come and go; a port connected again reports at once\n");
    CHECK(cellPadInit(7) == CELL_OK);
    CellPadInfo2 info;
    CHECK(cellPadGetInfo2(&info) == CELL_OK);
    CHECK(info.now_connect == 2);
    CHECK(info.port_status[0] == CELL_PAD_STATUS_CONNECTED);
    CHECK(info.port_status[1] == CELL_PAD_STATUS_CONNECTED);
    CHECK(info.port_status[2] == 0);
    CellPadData data;
    CHECK(cellPadGetData(1, &data) == CELL_OK);
    CHECK(data.len != 0);  // the first report
    CHECK(cellPadGetData(1, &data) == CELL_OK);
    CHECK(data.len == 0);  // nothing changed
    Detach(&b);
    Pump();
    CHECK(cellPadGetInfo2(&info) == CELL_OK);
    CHECK(info.port_status[1] == 0);
    CHECK(cellPadGetData(1, &data) != CELL_OK);  // no device
    Attach(&b, "pad B");
    Pump();
    CHECK(cellPadGetInfo2(&info) == CELL_OK);
    CHECK(info.port_status[1] == CELL_PAD_STATUS_CONNECTED);
    CHECK(cellPadGetData(1, &data) == CELL_OK);
    CHECK(data.len != 0);  // reports again, though its words are the ones it had before
    cellPadEnd();

    Detach(&b);
    Detach(&c);
    Pump();
    CHECK(sdl::PhysicalGamepadCount() == 0);
    sdl::Shutdown();
    std::printf("pad_hotplug: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
