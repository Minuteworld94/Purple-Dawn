// [spyro port] The Xbox 360 save screen (save_screen.h).
#include "spyro_port/save_screen.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

#include "k2000/core/IKSerializable.h"
#include "k2000/graphical/ui/CFlashMessageBox2d.h"
#include "k2000/io/IKFile.h"
#include "k2000/io/KFileSystem.h"
#include "k2000/io/LoadRequests.h"
#include "k2000/io/SaveData.h"
#include "k2000/logic/CDefaultGameManager.h"
#include "k2000/logic/CKGameSpawnPoint.h"
#include "k2000/logic/CKGameState.h"
#include "k2000/logic/IKPlayer.h"
#include "k2000/logic/io/CKLoadingManager.h"
#include "k2000/logic/ui/CKLocText.h"
#include "k2000/logic/ui/CLocManager.h"
#include "k2000/memory/KMemBuffer.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/Engine.h"
#include "k2000/misc/JobQueue.h"
#include "platform/cell/savedata.h"
#include "platform/config.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"

namespace spyro_port::savescreen {
namespace {
namespace fs = std::filesystem;
using Box = CFlashMessageBox2d;

constexpr int32_t kSlots = 5;
// SaveData.cpp's file names and sizes (the PS3 load's stat callback checks the sizes the same way).
constexpr uint32_t kSysDataSize = 0x4000;
constexpr uint32_t kUsrDataSize = 0x400;
const char kSysDataName[] = "SYS-DATA";
const char kUsrDataName[] = "USR-DATA";

// The 360's message box arguments: 1.0 (0x82064a1c) and no timeout (-1.0, 0x82087d38); the "Saving" / "Deleting" box
// has no button and closes itself after 1.0 s.
constexpr float kBoxX = 1.0f;
constexpr float kNoTimeout = -1.0f;
constexpr float kBusyTimeout = 1.0f;

// Our texts (the PS3 language files have none for these 360 messages; the 360's text ids in the comments).
enum TextId { kAskSave, kAskDeleteDamaged, kAskOverwrite, kAskDelete, kSaving, kDeleting, kSaved, kDamagedNotice, kTextCount };
const char16_t* const kTexts[kTextCount] = {
    u"Do you want to save your game?",                          // 0x159
    u"A damaged save was found. Do you want to delete it?",     // 0x133
    u"This slot already holds a save. Overwrite it?",           // 0x15b
    u"Do you want to delete this save?",                        // 0x15e
    u"Saving...",                                               // 0x196
    u"Deleting...",                                             // 0x194
    u"Your game has been saved.",                               // 0x14c
    u"A damaged save was found. It cannot be loaded.",          // the load's notice
};
const CKLocText* OurText(TextId id) {
    static CKLocText texts[kTextCount];
    texts[id].m_pText = reinterpret_cast<const uint16_t*>(kTexts[id]);
    return &texts[id];
}
// A text of the game's own (the PS3 language file).
const CKLocText* GameText(uint32_t id) { return g_pEngine->m_locManager->GetText(id); }

// The message boxes as the 360 flow pushes them (MessageBox_Push with no sender, so the flow polls with no sender too).
void Ask(const CKLocText* text) {
    MessageBox_Push(kBoxX, kNoTimeout, nullptr, text, Box::MSGBOX_COMBINE_YES_NO, Box::MSGBOX_BUTTON_YES, nullptr);
}
void Tell(const CKLocText* text) {
    MessageBox_Push(kBoxX, kNoTimeout, nullptr, text, Box::MSGBOX_COMBINE_OK, Box::MSGBOX_BUTTON_OK, nullptr);
}
void Busy(const CKLocText* text) {
    MessageBox_Push(kBoxX, kBusyTimeout, nullptr, text, Box::MSGBOX_COMBINE_NO_BUTTON, Box::kMsgBoxPending, nullptr);
}
int32_t Answer() { return MessageBox_TakeResult(nullptr); }
// The 360's 0x8211AA30: the box is answered (and taken off the queue), or none is left.
bool BoxGone() { return Answer() != Box::kMsgBoxPending || MessageBox_GetQueuedCount() == 0; }

IKPlayer* SlotPlayer(CDefaultGameManager* manager, int32_t slot) {
    return static_cast<IKPlayer*>(manager->m_players[slot + 1]);
}
SaveDataRequest& Request() { return g_pEngine->m_gameLoop->m_saveDataRequest; }

bool ReadFile(const fs::path& path, std::vector<uint8_t>* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}
uint64_t FileSize(const fs::path& path) {
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    return ec ? UINT64_MAX : size;
}

// One SYS-DATA (a K_GAME_MEMCARD object list: CKLoadingManager::LoadObjectList's layout, the count, then per object its
// handle, its end offset and its data) read into `slot`: the objects saved as player 0 and player 0's game state are
// loaded into the slot's player and its game state (their own Load, K_GAME_MEMCARD); every other object is skipped, so
// nothing of the running game changes. False when the list does not hold them.
bool LoadSlotObjects(CDefaultGameManager* manager, int32_t slot, const std::vector<uint8_t>& bytes) {
    IKPlayer* source = static_cast<IKPlayer*>(manager->m_players[0]);
    IKPlayer* target = SlotPlayer(manager, slot);
    if (source == nullptr || target == nullptr || source->m_pGameState == nullptr || target->m_pGameState == nullptr) {
        return false;
    }
    KMemBuffer buffer;
    buffer.Init(static_cast<int32_t>(kSysDataSize), 0);
    buffer.Resize(static_cast<int32_t>(kSysDataSize));
    std::memcpy(buffer.m_pData, bytes.data(), kSysDataSize);
    // The PS3 load's stream (SaveData.cpp ReadSecureFile / LoadSecureFile).
    IKFile* file = g_pEngine->m_fileSystem->OpenFile(reinterpret_cast<const char*>(&buffer), 2, KFileSystem::kDeviceMemory,
                                                     2, 0, -1, 0);
    if (file == nullptr) {
        buffer.Free();
        return false;
    }
    buffer.m_bExternal = 0;
    CKLoadingManager* loader = g_pEngine->m_objectDatabase;
    const int32_t oldType = loader->m_eSerializationType;
    loader->m_eSerializationType = K_GAME_MEMCARD;  // the handles decode by it (LoadObjectList sets it the same way)
    uint32_t count = 0;
    ReadU32LE(file, &count);
    bool gotPlayer = false;
    bool gotState = false;
    for (uint32_t i = 0; i < count && i < 0x100; ++i) {
        IKSerializable* object = nullptr;
        IKFile_ReadObjectRef(file, &object);
        uint32_t end = 0;
        ReadU32LE(file, &end);
        if (end > kSysDataSize || end < file->Tell()) break;  // not a list the game wrote
        if (object == source) {
            target->Load(file, K_GAME_MEMCARD);
            gotPlayer = true;
        } else if (object == source->m_pGameState) {
            target->m_pGameState->Load(file, K_GAME_MEMCARD);
            gotState = true;
        }
        file->Seek(static_cast<int32_t>(end), kSeekSet);
    }
    loader->m_eSerializationType = oldType;
    g_pEngine->m_fileSystem->CloseFile(file);
    buffer.Free();
    return gotPlayer && gotState;
}

// --- the save flow (the 360's 0x820B1C50; its state numbers in brackets) -----------------------------------------------
enum SaveState : uint8_t {
    kSaveIdle,     // [0] before the question
    kSaveAsk,      // [0] "Save your game?"
    kSaveChoose,   // [4] the slot screen
    kSaveConfirm,  // [7] overwrite, delete, or delete the damaged saves
    kSaveBusy,     // [5] the write or the delete, under the "Saving" / "Deleting" box
    kSaveFailed,   // (ours) the PS3's "Save failed! Retry?" (text 0x16a)
    kSaveDone,     // [9] "Your game has been saved."
};
struct SaveFlow {
    SaveState state = kSaveIdle;
    int32_t slot = -1;     // 360 gm[0x70]
    bool deleting = false;  // 360 gm+0x1f0: the delete mode
    bool writing = false;   // the PS3 save request is posted
    bool failed = false;
    uint32_t damaged = 0;  // 360 gm[0x265]: the damaged slots
};
SaveFlow g_save;

// [1] and [3]: the pause player's pad only (vt+0x234), the slots read; damaged saves: the question to delete them,
// else the slot screen (vt+0xb8 with 1).
void SaveShowSlots(CDefaultGameManager* manager) {
    manager->Vf234();
    g_save.damaged = ReadSlots(manager);
    g_save.deleting = false;
    if (g_save.damaged != 0) {
        for (int32_t i = 0; i < kSlots; ++i) {
            if ((g_save.damaged >> i) & 1u) {
                g_save.slot = i;
                break;
            }
        }
        g_save.deleting = true;
        Ask(OurText(kAskDeleteDamaged));
        g_save.state = kSaveConfirm;
        return;
    }
    manager->VfBC(1);
    g_save.state = kSaveChoose;
}

// [5] started: the PS3 save (SaveData_ListSave) aimed at the slot's folder, under the "Saving" box.
void SaveStartWrite(CDefaultGameManager* manager) {
    (void)manager;
    g_save.deleting = false;
    g_save.writing = true;
    g_save.failed = false;
    dotd::platform::SetSaveDataTarget(SlotFolder(g_save.slot).c_str());
    Request().Post(SaveDataRequest::kListSave);
    DOTD_LOG("[spyro port] save screen: saving in slot %d (%s)", g_save.slot + 1, SlotFolder(g_save.slot).c_str());
    Busy(OurText(kSaving));
    g_save.state = kSaveBusy;
}

// [5] started in the delete mode: the slot's folder and every damaged one removed, under the "Deleting" box.
void SaveStartDelete() {
    g_save.writing = false;
    uint32_t slots = g_save.damaged;
    if (g_save.slot >= 0 && g_save.slot < kSlots) slots |= 1u << g_save.slot;
    for (int32_t i = 0; i < kSlots; ++i) {
        if (((slots >> i) & 1u) == 0) continue;
        const bool removed = dotd::platform::DeleteSaveDataFolder(SlotFolder(i).c_str());
        DOTD_LOG("[spyro port] save screen: slot %d deleted%s", i + 1, removed ? "" : " (FAILED)");
    }
    g_save.damaged = 0;
    Busy(OurText(kDeleting));
    g_save.state = kSaveBusy;
}

// The flow's end: vt+0x238 (OnSaveGameDone) with `code` (0 saved, 1 cancelled), the request done.
bool SaveFinish(CDefaultGameManager* manager, uint8_t* done, int32_t* result, int32_t code) {
    g_save = SaveFlow{};
    manager->OnSaveGameDone(code);
    *done = 1;
    *result = 1;
    DOTD_LOG("[spyro port] save screen: %s", code == 0 ? "saved" : "closed without saving");
    return true;
}

// --- the load flow (the 360's 0x820B3948) ----------------------------------------------------------------------------
enum LoadState : uint8_t {
    kLoadIdle,
    kLoadNotice,  // [2] the damaged save notice
    kLoadChoose,  // [4] the slot screen (only the slots with a save can be chosen: AFC bit 3)
};
LoadState g_load = kLoadIdle;
}  // namespace

bool Enabled() {
    return dotd::platform::GetConfig().saveScreen == 1 && !dotd::platform::coop::IsActive();
}

std::string SlotFolder(int32_t slot) { return "BLUS30205-SPYRO08-SAVE-" + std::to_string(slot + 1); }

int32_t SaveFlowStep() { return g_save.state; }
int32_t LoadFlowStep() { return g_load; }
bool Showing() { return Enabled() && (g_save.state != kSaveIdle || g_load != kLoadIdle); }

uint32_t ReadSlots(CDefaultGameManager* manager) {
    uint32_t damaged = 0;
    const fs::path root = dotd::platform::SaveDataRoot();
    for (int32_t slot = 0; slot < kSlots; ++slot) {
        IKPlayer* player = SlotPlayer(manager, slot);
        if (player == nullptr) continue;
        player->m_bUsed = 0;
        player->m_unk09 = 0;
        const fs::path folder = root / SlotFolder(slot);
        std::error_code ec;
        if (!fs::is_directory(folder, ec)) continue;
        // A folder without the game's two files of their sizes is broken (as the PS3 load's stat callback finds it).
        std::vector<uint8_t> bytes;
        bool ok = FileSize(folder / kSysDataName) == kSysDataSize && FileSize(folder / kUsrDataName) == kUsrDataSize &&
                  ReadFile(folder / kSysDataName, &bytes) && bytes.size() == kSysDataSize &&
                  LoadSlotObjects(manager, slot, bytes);
        // The slot screen shows the save's level from its spawn point (no null test there).
        if (ok) {
            const CKGameState* state = player->m_pGameState;
            ok = state->m_pGameStructure != nullptr && state->m_pGameSpawnPoint != nullptr &&
                 state->m_pGameSpawnPoint->m_pGameStage != nullptr;
        }
        player->m_bUsed = 1;
        player->m_unk09 = ok ? 0 : 1;
        if (!ok) damaged |= 1u << slot;
        DOTD_LOG("[spyro port] save screen: slot %d: %s", slot + 1, ok ? "a save" : "a damaged save");
    }
    return damaged;
}

bool UpdateSaveFlow(CDefaultGameManager* manager, uint8_t* done, int32_t* result) {
    *result = 0;
    switch (g_save.state) {
    case kSaveIdle:
        if (!Enabled() || manager->m_bSaveRequestPosted != 0) return false;
        g_save = SaveFlow{};
        Ask(OurText(kAskSave));
        g_save.state = kSaveAsk;
        DOTD_LOG("[spyro port] save screen: save requested");
        return true;
    case kSaveAsk: {
        const int32_t answer = Answer();
        if (answer == Box::kMsgBoxPending) return true;
        if (answer == Box::MSGBOX_BUTTON_NO) return SaveFinish(manager, done, result, 1);  // only NO cancels ([0])
        SaveShowSlots(manager);
        return true;
    }
    case kSaveChoose: {
        int32_t choice[2] = {-1, 0};  // 360 gm[0x283]: the slot, gm[0x284]: the action (1 delete)
        if (manager->VfCC(1, choice) != 0) return true;  // vt+0xc8: still choosing
        manager->VfD0();                                 // vt+0xcc: the slot screen is done
        g_save.slot = choice[0];
        if (g_save.slot < 0 || g_save.slot >= kSlots) return SaveFinish(manager, done, result, 1);  // backed out
        if (SlotPlayer(manager, g_save.slot)->m_bUsed != 0) {
            g_save.deleting = choice[1] == 1;
            Ask(OurText(g_save.deleting ? kAskDelete : kAskOverwrite));
            g_save.state = kSaveConfirm;
            return true;
        }
        SaveStartWrite(manager);
        return true;
    }
    case kSaveConfirm: {
        const int32_t answer = Answer();
        if (answer == Box::kMsgBoxPending) return true;
        if (answer == Box::MSGBOX_BUTTON_NO) {  // back to the slot screen
            manager->VfBC(1);
            g_save.state = kSaveChoose;
            return true;
        }
        if (g_save.deleting) SaveStartDelete();
        else SaveStartWrite(manager);
        return true;
    }
    case kSaveBusy:
        if (g_save.writing) {
            if (Request().CheckDone() == 0) return true;
            g_save.writing = false;
            g_save.failed = g_saveDataResult != 0;
            if (g_save.failed) DOTD_LOG("[spyro port] save screen: the save failed (0x%08x)", static_cast<uint32_t>(g_saveDataResult));
        }
        if (!BoxGone()) return true;
        if (g_save.deleting) {  // [5] delete mode: the slots again ([1])
            SaveShowSlots(manager);
            return true;
        }
        if (g_save.failed) {
            Ask(GameText(0x16a));  // "Save failed! Retry?"
            g_save.state = kSaveFailed;
            return true;
        }
        // vt+0x230 (0x8238a928) answers 0 on the 360: no special case.
        Tell(OurText(kSaved));
        g_save.state = kSaveDone;
        return true;
    case kSaveFailed: {
        const int32_t answer = Answer();
        if (answer == Box::kMsgBoxPending) return true;
        if (answer == Box::MSGBOX_BUTTON_YES) {
            SaveShowSlots(manager);
            return true;
        }
        return SaveFinish(manager, done, result, 1);
    }
    case kSaveDone:
        if (!BoxGone()) return true;
        return SaveFinish(manager, done, result, 0);
    }
    return false;
}

bool UpdateLoadFlow(CDefaultGameManager* manager, uint8_t* done, int32_t* result) {
    *result = 0;
    switch (g_load) {
    case kLoadIdle: {
        // The PS3 load of a chosen slot is posted: the PS3 code takes its result (and its "Load failed! Retry?").
        if (!Enabled() || manager->m_bSaveRequestPosted != 0) return false;
        manager->Vf23C();  // vt+0x25c on the 360
        const uint32_t damaged = ReadSlots(manager);
        if (damaged != 0) {
            Tell(OurText(kDamagedNotice));
            g_load = kLoadNotice;
            return true;
        }
        manager->VfBC(1);
        g_load = kLoadChoose;
        DOTD_LOG("[spyro port] save screen: load requested");
        return true;
    }
    case kLoadNotice:
        if (!BoxGone()) return true;
        manager->VfBC(1);
        g_load = kLoadChoose;
        return true;
    case kLoadChoose: {
        int32_t choice[2] = {-1, 0};
        if (manager->VfCC(1, choice) != 0) return true;
        manager->VfD0();
        g_load = kLoadIdle;
        const int32_t slot = choice[0];
        if (slot < 0 || slot >= kSlots || SlotPlayer(manager, slot)->m_bUsed == 0 || SlotPlayer(manager, slot)->m_unk09 != 0) {
            manager->Vf240(1);  // backed out: the main menu
            *done = 1;
            *result = 1;
            DOTD_LOG("[spyro port] save screen: load closed");
            return true;
        }
        // The 360 copies the slot's player into player 0 here (vt+0x4c); the PC port loads the slot's folder through the
        // PS3 load instead (its objects, the options, player 6 and vt+0x240 as the PS3 game does).
        dotd::platform::SetSaveDataTarget(SlotFolder(slot).c_str());
        Request().Post(SaveDataRequest::kListLoad);
        manager->m_bSaveRequestPosted = 1;
        DOTD_LOG("[spyro port] save screen: loading slot %d (%s)", slot + 1, SlotFolder(slot).c_str());
        return true;
    }
    }
    return false;
}

}  // namespace spyro_port::savescreen
