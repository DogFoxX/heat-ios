// The game's own settings (Frostbite's), as it keeps them in memory: "Render.ResolutionScale" and the
// like. Classes and fields are found by their names in the game's type tables, so that a wrong address
// finds nothing instead of changing something else. Only for threads of the game.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace game {

struct Setting {
    enum Kind : uint8_t { kNone, kBool, kInt, kFloat, kEnum, kOther } kind = kNone;
    uint64_t address = 0; // of its value
    uint64_t type = 0;

    explicit operator bool() const { return kind != kNone; }
    std::string Text() const;
    bool Choose(const char *name) const; // one of an enumeration: "TemporalAA"; false: it has none of that name
};

// One class: "SimulationTimeSettings". Empty until the game has made it.
class Settings {
  public:
    explicit Settings(uint64_t object = 0, uint64_t type = 0) : object_(object), type_(type) {}
    explicit operator bool() const { return object_; }
    std::string name() const;
    Setting Find(const char *field) const;
    void Each(const std::function<void(const std::string &field, const Setting &)> &each) const;

    static Settings Get(const char *name);
    static void EachClass(const std::function<void(const Settings &)> &each);

  private:
    uint64_t object_, type_;
};

} // namespace game
