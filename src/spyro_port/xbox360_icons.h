// [spyro port] The Xbox 360 button pictures, read from the player's own Xbox 360 copy of the game (Button prompts'
// "Xbox 360", button_prompts.h). Nothing of the 360 game is in the port or its download: the launcher's "Xbox 360 game"
// row (or dotd --xbox360-icons PATH) reads the pictures from the player's disc image or folder once and keeps them in
// xbox360_icons.bin next to dotd.ini.
//
// Where they are: the 360 game's fonts are the PS3's (the same RenderWare 2D bitmap fonts "century" and "caramella"),
// and their button characters (0xe800 + 2 x button, + 1 the button pressed) show the 360's buttons where the PS3's
// show its own. They are in the language files of the first level, Data\LVL000\00LLC000.KXE (01.. the other
// languages): the font pages (RwImage chunks, 0x18, each after its name) and the fonts (Rt2dFont chunks, 0x199),
// laid out as in the PS3's .KP3 (RenderWare streams: little-endian).
//
// The way to them:
//  - the disc image: XDVDFS (the "MICROSOFT*XBOX*MEDIA" volume descriptor in sector 32 of the game partition: the
//    partition at 0 in a game-partition image, 0xfd90000 in a full XGD2 disc image, 0x2080000 XGD3, 0x18300000 XGD1),
//    the file found through its directories' trees; or a folder holding the disc's files (default.xex, Data);
//  - the .KXE: the 360's compressed title data ("XCTD"): a big-endian header (magic 0x0ff512ed, version, a word,
//    flags: bits 4-5 the block size 0x8000 << n, bits 6-21 the block count, bits 22-23 set: 32-bit table entries,
//    else 20-bit), the blocks' unpacked sizes bit-packed from the top bit, the blocks (block i in the file's bytes
//    [i x block size, (i + 1) x block size), block 0 after the header), each an LZX stream (window = the block size)
//    of frames (a big-endian u16 compressed size, then the bytes of 32 KB of output; 0 ends the block; a first byte
//    0xff: a u16 output size, then the u16 compressed size);
//  - LZX: decoded here (written for the port; no outside code). Each frame's bits start in its own bytes.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spyro_port::xbox360 {

// The button pictures from the 360 game at `source` (a disc image, the disc's folder, its Data folder or default.xex)
// written to `outPath` ("SIC2", see button_prompts.cpp). `message`: what was done, or what is wrong, for the player.
bool ExtractButtonIcons(const std::string& source, const std::string& outPath, std::string* message);

// (Tests.) An XCTD (.KXE) file unpacked.
bool UnpackXctd(const std::vector<uint8_t>& file, std::vector<uint8_t>* out, std::string* error);

}  // namespace spyro_port::xbox360
