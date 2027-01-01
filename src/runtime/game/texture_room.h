// What to do when the game's room for textures is too small for what it must have.
//
// The game puts textures into a room of a fixed size (722 MiB on the PS4) and throws out detail where it gets
// tight. Of each texture there is a part that it insists on and never throws out. A load waits until all of these
// are in. If they do not fit, the game asks for less detail of the new ones and tries again. If there is nothing
// left to take away it never tries again, and the load never ends: a black screen with music. With a smaller room
// (Texture Quality) that happens. So the room grows by what is missing, and then the game is made to try again.
// Plain C++, so that the PC can test it.
#pragma once
#include <algorithm>
#include <cstdint>

namespace game {

class TextureRoom {
public:
    struct Now {
        uint64_t size = 0, spare = 0; // bytes; the spare ones come on top
        uint64_t missing = 0;         // what the load waits for
        bool refused = false;         // a load waits, and it was told that there is no room
    };
    struct Step {
        uint64_t size = 0;  // the size that the room should get, or 0: stay
        bool again = false; // the game should try again
    };

    static constexpr int kPatience = 10;           // frames; the game's own next try comes in the same frame
    static constexpr uint64_t kMore = 16ull << 20; // more than is missing, so that not every load needs it
    static constexpr uint64_t kPage = 2ull << 20;  // the game's pages of it

    // Once a frame. `most` is the PS4's size.
    Step Frame(const Now &now, uint64_t most) {
        if (!now.refused) return frames_ = 0, grown_ = false, Step{};
        if (++frames_ < kPatience) return {};
        frames_ = 0;
        if (grown_ || !now.missing || now.size >= most) return grown_ = false, Step{0, true};
        grown_ = true; // the game changes the size in its own time, so the try comes later
        const uint64_t whole = now.size + now.missing + kMore + now.spare;
        return {std::min((whole + kPage - 1) / kPage * kPage - now.spare, most), false};
    }

private:
    int frames_ = 0;
    bool grown_ = false;
};

} // namespace game
