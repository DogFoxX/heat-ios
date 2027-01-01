// The game draws its button prompts from pictures of PlayStation's buttons, one each. While an Xbox controller is used
// ours take their place as they are filled from memory: same size and format, known by what they hold.
// The file is made by tools/button_icons.py.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace gpu {

class ButtonIcons {
  public:
    // False: not such a file. `file` must stay.
    bool Open(const void *file, size_t bytes);
    // What to take for a picture's blocks, in rows and just as many; null: it is none of the game's buttons.
    const uint8_t *Find(const uint8_t *blocks, size_t bytes) const;

  private:
    const uint8_t *file_ = nullptr;
    uint32_t count_ = 0;
};

inline std::atomic<const ButtonIcons *> wanted_icons{nullptr}; // null: the game's own

} // namespace gpu
