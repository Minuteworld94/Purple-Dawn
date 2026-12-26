// [spyro port] save_screen_test - the Xbox 360 save screen in the PC port (spyro_port/save_screen.h). Needs the game, draws
// (DOTD_SPYRO_SHOTS=<folder> for the pictures) and its own save folder: DOTD_SAVEDATA_DIR must name a folder with "test"
// in its name (the test deletes the slot folders there). DOTD_SAVE_SCREEN_PHASE picks the run:
// - save (the default): a new game, then at a save request the 360 flow: "save your game?", the slot screen, a save in
//   slot 1, slot 1 overwritten (NO first, then YES), a save in slot 2, slot 2 deleted from the slot screen, a cancel.
//   Checks the folders, and that slot 1 read back holds the saved game (ReadSlots against player 0).
// - load (after save): the main menu's Load game shows the slot screen; slot 1 loads (the PS3 load) and the game goes on.
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>

#include "../c15/boot_helper.h"
#include "Spyro2008/logic/CKS08GameManager.h"
#include "k2000/io/SaveData.h"
#include "k2000/logic/CKGameState.h"
#include "k2000/logic/IKPlayer.h"
#include "k2000/misc/CKGameLoop.h"
#include "k2000/misc/CoreSingletons.h"
#include "k2000/misc/Engine.h"
#include "k2000/misc/JobQueue.h"
#include "platform/cell/pad.h"
#include "platform/cell/savedata.h"
#include "platform/config.h"
#include "platform/gfx/device.h"
#include "platform/sdl/app.h"
#include "spyro_port/save_screen.h"

namespace {
namespace fs = std::filesystem;
namespace ss = spyro_port::savescreen;

uint16_t g_d1 = 0, g_d2 = 0;
bool TestPad(int port, uint16_t words[24]) {
    if (port != 0) return false;
    std::memset(words, 0, 24 * sizeof(uint16_t));
    words[CELL_PAD_BTN_OFFSET_DIGITAL1] = g_d1;
    words[CELL_PAD_BTN_OFFSET_DIGITAL2] = g_d2;
    for (int i = CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X; i <= CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y; ++i) words[i] = 0x80;
    return true;
}
CKS08GameManager* M() { return static_cast<CKS08GameManager*>(g_pEngine->m_gameManager); }
IKPlayer* Player(int i) { return static_cast<IKPlayer*>(M()->m_players[i]); }
const char* g_shots = nullptr;
uint32_t g_frame = 0;
int g_failures = 0;
int g_lastKey = -1;

// One frame; a "trace:" line when the loop mode, the game state, the interface or a flow's step changes.
void Step() {
    c15::RunFrame();
    ++g_frame;
    const int key = g_pCKGameLoop->m_mode * 1000000 + M()->m_gameState.m_ui8Current * 10000 +
                    M()->m_interfaceState.m_ui8Current * 10 + ss::SaveFlowStep() + ss::LoadFlowStep();
    if (key != g_lastKey) {
        std::printf("trace: frame %u mode %d state %d interface 0x%x save step %d load step %d boxes %d\n", g_frame,
                    g_pCKGameLoop->m_mode, M()->m_gameState.m_ui8Current, M()->m_interfaceState.m_ui8Current,
                    ss::SaveFlowStep(), ss::LoadFlowStep(), MessageBox_GetQueuedCount());
        g_lastKey = key;
    }
}
void Steps(int n) {
    for (int i = 0; i < n; ++i) Step();
}
bool WaitFor(const std::function<bool()>& done, int frames) {
    for (int i = 0; i < frames; ++i) {
        if (done()) return true;
        Step();
    }
    return done();
}
void Press(uint16_t d1, uint16_t d2, int after = 20) {
    g_d1 = d1;
    g_d2 = d2;
    Steps(4);
    g_d1 = g_d2 = 0;
    Steps(after);
}
void Cross(int after = 20) { Press(0, CELL_PAD_CTRL_CROSS, after); }
// The game's YES / NO boxes answer with the focused button (Circle does not answer them): NO is the second.
void AnswerNo() {
    Press(CELL_PAD_CTRL_DOWN, 0, 30);
    Cross(0);
}
// About a second of game time (the test's frames are 1..7 ms): menus have faded in and take input.
const int kSettle = 250;
void Shot(const char* name) {
    if (g_shots == nullptr) return;
    const std::string path = std::string(g_shots) + "/" + name + ".png";
    std::printf("shot: %s (frame %u)\n", path.c_str(), g_frame);
    dotd::gfx::SaveScreenshot(path.c_str());
}
void Check(bool ok, const char* what) {
    std::printf("save_screen: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
bool HasSave(int slot) {
    std::error_code ec;
    const fs::path folder = fs::path(dotd::platform::SaveDataRoot()) / ss::SlotFolder(slot);
    return fs::file_size(folder / "SYS-DATA", ec) == 0x4000 && fs::file_size(folder / "USR-DATA", ec) == 0x400;
}
bool SaveFlowRunning() { return (M()->m_flags64 & 2u) != 0; }
bool InGame() { return g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current == 7; }
// A save request (as a save point's message 0x93f) up to the slot screen.
bool OpenSlotScreen(const char* askShot, const char* slotsShot) {
    M()->RequestSave(0, 0);  // vt+0x104
    if (!WaitFor([] { return ss::SaveFlowStep() == 1 && MessageBox_GetQueuedCount() > 0; }, 600)) return false;
    Steps(kSettle);
    if (askShot != nullptr) Shot(askShot);
    Cross();
    if (!WaitFor([] { return ss::SaveFlowStep() == 2 && M()->m_interfaceState.m_ui8Current == 0x12; }, 600)) return false;
    Steps(kSettle);
    if (slotsShot != nullptr) Shot(slotsShot);
    return true;
}
// From the "saved" box to the game again.
bool FinishSave(const char* savingShot, const char* savedShot) {
    Steps(8);
    if (savingShot != nullptr) Shot(savingShot);
    if (!WaitFor([] { return ss::SaveFlowStep() == 6; }, 3000)) return false;
    Steps(kSettle);
    if (savedShot != nullptr) Shot(savedShot);
    Cross();
    return WaitFor([] { return !SaveFlowRunning() && InGame(); }, 600);
}

// Boot to the game (the experiment's path: a new game, the opening video skipped, the tutorial pages closed).
bool NewGame() {
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(90);
    for (int k = 0; k < 6 && g_pCKGameLoop->m_mode == 5; ++k) {
        Cross(0);
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step();
    }
    for (int i = 0; i < 3000 && !InGame(); ++i) Step();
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
    for (int i = 0; i < 2000 && M()->m_interfaceState.m_ui8Current != 0x10; ++i) Step();
    Steps(60);
    for (int k = 0; k < 12 && M()->m_interfaceState.m_ui8Current == 0x10; ++k) Cross(40);
    Steps(120);
    return InGame();
}

int PhaseSave() {
    for (int i = 0; i < 5; ++i) dotd::platform::DeleteSaveDataFolder(ss::SlotFolder(i).c_str());
    if (!c15::BootToFrontEnd()) return 77;
    dotd::platform::MutableConfig().buttonPrompts = 1;
    dotd::platform::MutableConfig().saveScreen = 1;
    Check(ss::Enabled(), "the option is on");
    Check(NewGame(), "in game");
    Shot("00_in_game");

    // 1. A save in the empty slot 1.
    Check(OpenSlotScreen("01_ask_save", "02_slots_empty"), "save 1: the question, then the slot screen");
    bool empty = true;
    for (int i = 1; i <= 5; ++i) empty = empty && Player(i)->m_bUsed == 0;
    Check(empty, "save 1: the five slots are empty");
    Cross(0);  // slot 1
    Check(FinishSave("03_saving", "04_saved"), "save 1: saving, saved, back in game");
    Check(HasSave(0), "save 1: BLUS30205-SPYRO08-SAVE-1 has SYS-DATA and USR-DATA");
    // Slot 1 read back: the save's player and game state, as player 0 left them (the game ran a few frames since).
    {
        const uint32_t damaged = ss::ReadSlots(M());
        const CKGameState* a = Player(0)->m_pGameState;
        const CKGameState* b = Player(1)->m_pGameState;
        Check(damaged == 0 && Player(1)->m_bUsed == 1 && Player(1)->m_unk09 == 0, "slot 1 reads back as a save");
        Check(b->m_pGameSpawnPoint == a->m_pGameSpawnPoint && b->m_pGameSpawnPoint != nullptr,
              "slot 1's spawn point is the game's");
        Check(b->m_vbModuleStates.m_ui32NbUsedElt == a->m_vbModuleStates.m_ui32NbUsedElt &&
                  std::memcmp(b->m_vbModuleStates.m_pBlock, a->m_vbModuleStates.m_pBlock, a->m_vbModuleStates.m_ui32NbUsedElt) == 0,
              "slot 1's module states are the game's");
        Check(Player(1)->m_baLevelSaved == Player(0)->m_baLevelSaved, "slot 1's saved levels are the game's");
        std::printf("save_screen: play time slot 1 %08x, game %08x\n", Player(1)->m_unk10, Player(0)->m_unk10);
        bool others = true;
        for (int i = 2; i <= 5; ++i) others = others && Player(i)->m_bUsed == 0;
        Check(others, "slots 2 to 5 stay empty");
    }
    Steps(60);

    // 2. Slot 1 again: the overwrite question, NO (back to the slots), then YES.
    Check(OpenSlotScreen(nullptr, "05_slots_one_used"), "save 2: the slot screen");
    Cross(0);
    Check(WaitFor([] { return ss::SaveFlowStep() == 3; }, 300), "save 2: slot 1 asks to overwrite");
    Steps(kSettle);
    Shot("06_overwrite");
    AnswerNo();
    Check(WaitFor([] { return ss::SaveFlowStep() == 2; }, 300), "save 2: NO goes back to the slots");
    Steps(kSettle);
    Cross(0);
    Check(WaitFor([] { return ss::SaveFlowStep() == 3; }, 300), "save 2: the overwrite question again");
    Steps(kSettle);
    Cross(0);  // YES (the default button)
    Check(FinishSave(nullptr, nullptr), "save 2: slot 1 overwritten");
    Check(HasSave(0), "save 2: slot 1 still holds a save");
    Steps(60);

    // 3. Slot 2.
    Check(OpenSlotScreen(nullptr, nullptr), "save 3: the slot screen");
    Press(CELL_PAD_CTRL_RIGHT, 0, kSettle);  // the slots are side by side
    Shot("07_slot2_focused");
    Cross(0);
    Check(FinishSave(nullptr, nullptr), "save 3: saved in slot 2");
    Check(HasSave(1), "save 3: BLUS30205-SPYRO08-SAVE-2 written");
    Steps(60);

    // 4. Slot 2 deleted from the slot screen (the slot screen's delete button), then backed out.
    Check(OpenSlotScreen(nullptr, "08_slots_two_used"), "delete: the slot screen");
    Press(CELL_PAD_CTRL_RIGHT, 0, kSettle);
    const struct {
        uint16_t d1, d2;
        const char* name;
    } kButtons[] = {{0, CELL_PAD_CTRL_SQUARE, "Square"}, {0, CELL_PAD_CTRL_TRIANGLE, "Triangle"},
                    {CELL_PAD_CTRL_SELECT, 0, "Select"}};
    const char* deleteButton = nullptr;
    for (const auto& button : kButtons) {
        Press(button.d1, button.d2, 0);
        if (WaitFor([] { return ss::SaveFlowStep() == 3; }, kSettle)) {
            deleteButton = button.name;
            break;
        }
    }
    std::printf("save_screen: the delete button: %s\n", deleteButton != nullptr ? deleteButton : "none found");
    Check(deleteButton != nullptr, "delete: a slot screen button asks to delete slot 2");
    if (deleteButton != nullptr) {
        Steps(kSettle);
        Shot("09_delete_question");
        Cross(0);  // YES
        Steps(8);
        Shot("10_deleting");
        Check(WaitFor([] { return ss::SaveFlowStep() == 2; }, 3000), "delete: the slots again");
        Steps(kSettle);
        Shot("11_after_delete");
        Check(!HasSave(1) && HasSave(0), "delete: slot 2's folder is gone, slot 1's stays");
    }
    Press(0, CELL_PAD_CTRL_CIRCLE, 0);  // back
    Check(WaitFor([] { return !SaveFlowRunning() && InGame(); }, 600), "delete: backing out of the slots ends the flow");
    Steps(60);

    // 5. NO at the first question.
    M()->RequestSave(0, 0);
    Check(WaitFor([] { return ss::SaveFlowStep() == 1 && MessageBox_GetQueuedCount() > 0; }, 600), "cancel: the question");
    Steps(kSettle);
    AnswerNo();
    Check(WaitFor([] { return !SaveFlowRunning() && InGame(); }, 600), "cancel: NO ends the flow");
    Steps(120);
    Shot("12_back_in_game");
    Check(InGame() && HasSave(0) && !HasSave(1), "the game goes on; slot 1 kept");
    std::printf("save_screen_test: save phase, %u frames, %d failure(s)\n", g_frame, g_failures);
    return g_failures != 0 ? 1 : 0;
}

int PhaseLoad() {
    if (!c15::BootToFrontEnd()) return 77;
    dotd::platform::MutableConfig().buttonPrompts = 1;
    dotd::platform::MutableConfig().saveScreen = 1;
    for (int i = 0; i < 3000 && M()->m_gameState.m_ui8Current != 5; ++i) Step();
    Steps(60);
    Press(CELL_PAD_CTRL_START, 0, 0);
    for (int i = 0; i < 600 && M()->m_gameState.m_ui8Current != 6; ++i) Step();
    Steps(90);
    Check(M()->m_gameState.m_ui8Current == 6, "the main menu");
    Shot("20_main_menu");
    Press(CELL_PAD_CTRL_DOWN, 0, 30);  // Load game
    Cross(0);
    Check(WaitFor([] { return ss::LoadFlowStep() == 2 && M()->m_interfaceState.m_ui8Current == 0x12; }, 900),
          "Load game shows the slot screen");
    Steps(kSettle);
    Shot("21_load_slots");
    Check(Player(1)->m_bUsed == 1 && Player(1)->m_unk09 == 0 && Player(2)->m_bUsed == 0, "slot 1 holds a save, slot 2 none");
    Cross(0);  // slot 1
    bool loaded = WaitFor([] { return (M()->m_flags64 & 4u) == 0 && dotd::platform::SaveDataWorkerIdle(); }, 3000);
    Check(loaded && g_saveDataResult == 0, "slot 1 loads (the PS3 load, result 0)");
    Steps(90);
    Shot("22_after_load");
    for (int k = 0; k < 6 && g_pCKGameLoop->m_mode == 5 && M()->m_gameState.m_ui8Current != 7; ++k) {
        Cross(0);
        for (int i = 0; i < 150 && g_pCKGameLoop->m_mode == 5; ++i) Step();
    }
    Check(WaitFor([] { return InGame(); }, 6000), "the loaded game runs");
    Steps(120);
    Shot("23_loaded_in_game");
    std::printf("save_screen_test: load phase, %u frames, %d failure(s)\n", g_frame, g_failures);
    return g_failures != 0 ? 1 : 0;
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_shots = std::getenv("DOTD_SPYRO_SHOTS");
    const char* saves = std::getenv("DOTD_SAVEDATA_DIR");
    std::string lower = saves != nullptr ? saves : "";
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (g_shots == nullptr || lower.find("test") == std::string::npos) {
        std::printf("save_screen_test: set DOTD_SPYRO_SHOTS=<folder> and DOTD_SAVEDATA_DIR=<a test folder> (the test "
                    "deletes its slot folders there)\n");
        return 77;
    }
    dotd::platform::SetSaveDataRoot(saves);
    const char* phase = std::getenv("DOTD_SAVE_SCREEN_PHASE");
    const bool load = phase != nullptr && std::strcmp(phase, "load") == 0;
    dotd::platform::SetPadSource(&TestPad);
    dotd::platform::Config& config = dotd::platform::MutableConfig();
    dotd::platform::LoadConfig(0, nullptr, config);
    config.hiddenWindow = true;
    config.vsync = false;
    config.frameRate = 0;
    // The dotd.ini's resolution, as the game starts (main.cpp): another shape than 16:9 widens the view.
    const dotd::gfx::ScreenSize screen = dotd::gfx::ScreenSizeFor(config.renderWidth, config.renderHeight);
    dotd::gfx::ConfigureScreen(screen);
    std::printf("%s: rendering %dx%d pixels, the game's frame buffer %dx%d\n", "save_screen_test", screen.pixelWidth,
                screen.pixelHeight, screen.gameWidth, screen.gameHeight);
    if (!(dotd::platform::sdl::Init(config) && dotd::gfx::Init(screen.gameWidth, screen.gameHeight))) {
        std::printf("save_screen_test: no OpenGL 3.3 device\n");
        return 77;
    }
    const int code = load ? PhaseLoad() : PhaseSave();
    std::fflush(stdout);
    std::_Exit(code);
}
