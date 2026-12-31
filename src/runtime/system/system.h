// What the console's system software tells the game: who plays, in what language, which DLC there are.
// The app fills this in before the game starts.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace content {
struct Parameters;
}

namespace console {

struct Setup {
    int32_t language = 1;               // the PS4's numbers: 1 US English
    int32_t user = 0x10000000;
    std::string user_name = "Player";
    std::string saves;                  // folder of this user's saves for this game
    std::string temporary;              // folder behind /temp0
    std::vector<std::string> dlc;       // content IDs; their images need not be readable
    std::vector<uint8_t> chunks;        // the package's playgo-chunk.dat, may be empty
    int32_t user_defined[4] = {};       // from param.sfo
};
extern Setup setup;

// A question or message of the game for the player.
struct Question {
    std::string text;
    std::vector<std::string> buttons; // none: it stays until the game takes it away
    bool can_cancel = false;
    int progress = -1; // percent, or no bar
};
// Set by the app. ask shows a question and calls answer once, from any thread: the button's number,
// or -1 for cancelled. dismiss takes away what is shown. Without them the first button is taken.
struct Dialogs {
    std::function<void(const Question &, std::function<void(int button)> answer)> ask;
    std::function<void()> dismiss;
};
extern Dialogs dialogs;

// Saves that were being written when the app ended go back to how they were. Called at the start.
void RepairSaves();

struct Controller {
    enum Button : uint32_t {
        kL3 = 2, kR3 = 4, kOptions = 8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kL2 = 0x100, kR2 = 0x200, kL1 = 0x400, kR1 = 0x800,
        kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000, kSquare = 0x8000, kTouchPad = 0x100000,
    };
    bool connected = false;
    uint32_t buttons = 0;
    uint8_t left_x = 128, left_y = 128, right_x = 128, right_y = 128, l2 = 0, r2 = 0; // up is 0
};
// Set by the app; called on the game's threads, several times a frame.
extern std::function<Controller()> controller;
extern std::function<void(uint8_t large, uint8_t small)> rumble;

// Something the game asks for with sceSystemServiceReceiveEvent.
void PushSystemEvent(int32_t type);

// The player has logged in: PSN tells the game that they are signed out there.
void UserLoggedIn();

} // namespace console
