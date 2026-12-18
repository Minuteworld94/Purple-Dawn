// [spyro port] The Xbox 360 save screen (PC Settings "Save screen", dotd.ini save_screen = ps3 | xbox360; off by default).
//
// The PS3 game saves and loads through the console's own save data list (cellSaveDataListSave2 / ListLoad2), which the PC
// port answers without a screen (platform/cell/savedata.cpp): at a save point the game freezes for a moment and goes on.
// The Xbox 360 game (same engine, same menus) shows its own screens instead, and they are all in the PS3 data too: the
// slot screen (menu 0x12, CKS08MenuSelectSlot, five slots) and the game's message boxes. This file runs the 360's save and
// load flows (the 360 executable's 0x820B1C50 and 0x820B3948, decompiled from the user's 360 copy) with the decomp's
// own functions, mapped one for one through the 360 game manager's vtable (0x82077ef0):
//   360 vt+0xb8  0x822B1950 -> CKS08GameManager::VfBC  (the slot screen opened)
//   360 vt+0xc8  0x822B1A08 -> CKS08GameManager::VfCC  (one frame of it; the chosen slot and action)
//   360 vt+0xcc  0x822B1AF0 -> CKS08GameManager::VfD0  (the slot screen told the choice is done)
//   360 vt+0x254 0x822B1620 -> Vf234, vt+0x258 0x822B1688 -> OnSaveGameDone, vt+0x25c / +0x260 -> Vf23C / Vf240
//   360 message boxes 0x8211AA30 / 0x8211A980 -> MessageBox_Push / MessageBox_TakeResult (k2000/misc/JobQueue.h)
// The 360 kept its saves as Xbox content (one per slot) and loaded each into its slot's player (players[slot + 1]); here
// slot i is the PS3 save folder BLUS30205-SPYRO08-SAVE-<i + 1> in the save root (the PS3 files as they are, so saves
// work with either screen), and its SYS-DATA is read into players[slot + 1] (ReadSlots). The writes and the load itself
// stay the PS3 code's (SaveData_ListSave / ListLoad), aimed at the slot's folder (SetSaveDataTarget).
// The PS3 language files have no text for the 360's messages ("-NO TRC DEFINED-"), so the boxes say short English lines
// of ours; "Save failed! Retry?" is the PS3's own text 0x16a. Off in online co-op (each PC has its own saves).
#pragma once
#include <cstdint>
#include <string>

class CDefaultGameManager;

namespace spyro_port::savescreen {

// The option is on (save_screen = xbox360) and no online co-op runs.
bool Enabled();

// The hooks at the top of CDefaultGameManager::UpdateSaveGameFlow / UpdateLoadGameFlow (the save data requests of the
// game loop's mode 2, while the game is frozen). True: the 360 flow handled the frame and *result is the function's
// answer (*done set when the flow ends); false: the PS3 code runs (the option is off, or the PS3 load of the chosen slot
// is posted and the PS3 code takes its result).
bool UpdateSaveFlow(CDefaultGameManager* manager, uint8_t* done, int32_t* result);
bool UpdateLoadFlow(CDefaultGameManager* manager, uint8_t* done, int32_t* result);

// The five slots' save folders read into players[1..5] (m_bUsed: a save; m_unk09: a damaged one); the bits of the
// damaged slots (bit i: slot i). Called by the flows; the test calls it too.
uint32_t ReadSlots(CDefaultGameManager* manager);
// Slot `slot`'s (0..4) folder name.
std::string SlotFolder(int32_t slot);

// The flows' steps (for the test): save 0 idle, 1 "save your game?", 2 the slots, 3 overwrite / delete question,
// 4 saving or deleting, 5 "save failed", 6 "saved"; load 0 idle, 1 the damaged save notice, 2 the slots.
int32_t SaveFlowStep();
int32_t LoadFlowStep();

// A 360 screen of the flows is up. The PS3 game covers the whole screen in black while a save data request runs (the
// system's save list is drawn over it on the console); the 360 screens are drawn by the game itself, under that cover,
// so CManager2d_DrawSystemMessageOverlay leaves it out while this is true.
bool Showing();

}  // namespace spyro_port::savescreen
