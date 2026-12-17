// [spyro port] Button prompts: PS3 (the original) or Xbox 360 (PC Settings "Button prompts", dotd.ini button_prompts).
//
// Every controller button the game shows - in the menus' help bars, the tutorials' texts, the QTE icons - is a glyph of
// its bitmap fonts: the font character 0xe800 + 2 x the button (CKInput::GetActionButtonGlyph; + 1 is the same button
// pressed, the QTEs' blink), the button numbered as PS3PadDevice decodes the pad (0..3 left stick up / down / left /
// right, 4..7 d-pad, 8..0xb right stick, 0xc cross, square, circle, triangle, L1, L2, R1, R2, start, select, L3, R3).
// The font pages are images loaded with each level (CManager2d's LoadFontTextures). For the Xbox 360 prompts the
// rectangles of those glyphs are redrawn on the pages with the Xbox buttons (A for cross, B circle, X square, Y
// triangle, LB / RB / LT / RT, Start, Back, the sticks and the d-pad) and the pages sent again to the GPU; back to PS3
// the kept original page goes back. Everything that shows a button picks it up, the QTEs included.
//
// The pictures: the Xbox 360 game's own button icons when a file of them is found (the 360 recomp's ui_cache/icons.bin,
// "SICN": env DOTD_XBOX_ICONS, else xbox360_icons.bin next to dotd.ini) - the player's own copy, never shipped - else
// look-alikes drawn here (no Microsoft art in the port).
#pragma once
#include <cstdint>
#include <string>

class CManager2d;
struct RwImage;
struct RwRaster;

namespace spyro_port::buttons {

// LoadFontTextures: a font page and the image it was made from (copied; the game destroys its image as before).
void KeepFontPage(RwRaster* raster, const RwImage* image);
// After a font load (LoadFonts / LoadLocalizedFonts): the button glyphs of the manager's fonts found on the kept pages
// (pages without any are let go), and the setting applied to them.
void OnFontsLoaded(CManager2d* manager);
// The setting changed (the PC Settings screen; main thread): the loaded pages redrawn.
void Apply();

// Which pictures the Xbox prompts use now: "Xbox 360 icons file" or "built-in look-alikes".
const char* XboxSource();

// Test (tests/spyro_port): the button glyphs of the loaded fonts, written as a picture (PNG) with each glyph's code
// under it; and the font page of glyph `code` of the font that has it (0 when none) - for the overlay's own prompts.
bool DumpGlyphSheet(const std::string& path);
struct Glyph {
    const void* font = nullptr;  // an Rt2dFont that has the code
    int code = 0;
};
Glyph FindGlyphFont(int code);

}  // namespace spyro_port::buttons
