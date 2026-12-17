// [spyro port] The PC Settings screen (the 360 recomp's "Recomp Settings", renamed). The game's Options screens (the
// main menu's, menu 0x19, and the pause menu's, 0x17) show "SELECT: PC Settings" in a corner; SELECT opens it over the
// game, drawn with the game's own font. Up / down picks a row, left / right (or cross) changes it, circle (or SELECT /
// START) closes it. Every change applies at once (the resolution at the next start) and is saved in dotd.ini, keeping
// the file's other lines. While it is open the game sees no input.
#pragma once
#include <cstdint>

class CManager2d;

namespace spyro_port::settings {

// The pad filter's part (port 0; main thread, from the game's pad read): opens the screen, drives it while open and
// hides the pad from the game then. True when it took the pad.
bool FilterPad(int port, uint16_t words[24]);
// Its drawing (and the hint on the Options screens), from DrawOverlay.
void Draw(CManager2d* manager);
bool IsOpen();

// Test hooks (tests/spyro_port): open / close it, and the rows as text ("name: value" per line, the picked one marked).
void OpenForTest();
void CloseForTest();
const char* DescribeForTest();

}  // namespace spyro_port::settings
