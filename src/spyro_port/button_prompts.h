// [spyro port] Button prompts: PS3 (the original), Xbox 360 or Claude (PC Settings "Button prompts", dotd.ini
// button_prompts = ps3 | xbox360 | claude).
//
// Every controller button the game shows - in the menus' help bars, the tutorials' texts, the QTE icons - is a glyph of
// its bitmap fonts: the font character 0xe800 + 2 x the button (CKInput::GetActionButtonGlyph; + 1 is the same button
// pressed, the QTEs' blink), the button numbered as PS3PadDevice decodes the pad (0..3 left stick up / down / left /
// right, 4..7 d-pad, 8..0xb right stick, 0xc cross, square, circle, triangle, L1, L2, R1, R2, start, select, L3, R3).
// The font pages are images loaded with each level (CManager2d's LoadFontTextures). For Xbox 360 and Claude the
// rectangles of those glyphs are redrawn on the pages with Xbox-style buttons (A for cross, B circle, X square, Y
// triangle, LB / RB / LT / RT, Start, Back, the sticks and the d-pad) and the pages sent again to the GPU; back to PS3
// the kept original page goes back. Everything that shows a button picks it up, the QTEs included.
//
// The pictures: Xbox 360 the 360 game's own (its fonts' button glyphs, the pressed ones included), read from the
// player's own 360 game by the launcher into xbox360_icons.bin next to dotd.ini (xbox360_icons.h; env DOTD_XBOX_ICONS
// another file; the 360 recomp's ui_cache/icons.bin is read too) - never shipped: without the file Xbox 360 cannot be
// picked (PC Settings greys it out) and a dotd.ini that asks for it shows Claude's. Claude: look-alikes drawn here
// (no Microsoft art in the port).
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

// What the button glyphs show now: 0 PS3, 1 Xbox 360, 2 Claude (the setting; Xbox 360 without its pictures: 2).
int Shown();
// The Xbox 360 pictures are there (the file made from the player's 360 game); Recheck: look for the file again when it
// was not there (PC Settings opening: the launcher may have made it meanwhile).
bool HaveXbox360Pictures();
void RecheckXbox360Pictures();
// Where they are kept (and where dotd --xbox360-icons writes them).
std::string Xbox360PicturesPath();

// Test (tests/spyro_port): the button glyphs of the loaded fonts, written as a picture (PNG) with each glyph's code
// under it; and the font page of glyph `code` of the font that has it (0 when none) - for the overlay's own prompts.
bool DumpGlyphSheet(const std::string& path);
struct Glyph {
    const void* font = nullptr;  // an Rt2dFont that has the code
    int code = 0;
};
Glyph FindGlyphFont(int code);

}  // namespace spyro_port::buttons
