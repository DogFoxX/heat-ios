// What Draw Distance may leave out sooner, by the name of an object's model (docs/RUNTIME.md, "The game's own settings").
#pragma once
#include <string_view>

namespace game {

// Trees, fences, lamps, signs, rubbish and houses are in "worldassets...". Far roads, hills and the skyline are models of their
// own ("levels/mainlevel/vistas/..."), so they stay, as does everything that is not known. Of the scenery these stay too: what one
// drives on or has to find the way by, what belongs to a race or the police, and houses that are seen from far away.
inline bool IsScenery(std::string_view model, float radius) {
    constexpr float kLarge = 50; // metres
    if (!model.starts_with("worldassets")) return false;
    if (model.find("/vegetation/") != model.npos) return true;
    for (const char *stays : {"/roads/", "/plots/", "/water/", "/bridges/", "brdg_", "tnnl_", "/freeway/", "chevron", "/gameplay/", "terrain",
                              "cliff", "rock"})
        if (model.find(stays) != model.npos) return false;
    return radius < kLarge;
}

} // namespace game
