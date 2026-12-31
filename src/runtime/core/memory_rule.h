// Which settings fit into the memory that iOS gives the app (docs/DESIGN.md, "Settings that take memory").
// Everything in MiB. Plain C, so that the launcher can use it and the PC can test it.
#pragma once
#include <stdbool.h>

// The most that races took on the iPhone, both drawn at 768x432, without what is counted below: 5,482 in 0.3.6-1 with
// half the room for textures; 5,732 in 0.3.4-1 with all of it, 136 of them pictures that were there twice. One race
// each. In it are up to 500 of textures that texture_store.mm gives up when it gets tight.
static const double kMemoryRest = 5430, kMemoryCanShrink = 500;
static const double kMemoryFullTextures = 120; // that the PS4's room for textures takes more than half of it (heat-pc: 260)
static const double kMemoryLeaveFree = 500;   // as texture_store.mm does

struct HeatMemoryChoice {
    bool full_textures;
    double scale;     // percent of 1920x1080 on the screen, before the menus
    double upscaling; // factor each way that MetalFX enlarges by; 0: it is off
};

static const double kLeastScale = 25, kScaleStep = 5;

// Percent that the game is drawn at.
static inline double HeatMemoryDrawn(struct HeatMemoryChoice c) {
    const double drawn = c.upscaling > 0 ? c.scale / c.upscaling : c.scale;
    return drawn > kLeastScale ? drawn : kLeastScale;
}

static inline double HeatMemoryNeeded(struct HeatMemoryChoice c) {
    const double drawn = HeatMemoryDrawn(c) / 100, shown = c.scale / 100;
    // Targets of every kind, 128 MiB at 1280x720, and what MetalFX makes of the world.
    return kMemoryRest + (c.full_textures ? kMemoryFullTextures : 0) + 288 * drawn * drawn + (c.upscaling > 0 ? 16 * shown * shown : 0);
}

static inline bool HeatMemoryFits(double limit, struct HeatMemoryChoice c) { return HeatMemoryNeeded(c) + kMemoryLeaveFree <= limit; }

// The highest scale up to the chosen one that fits; the lowest one is always allowed.
static inline int HeatMemoryScale(double limit, struct HeatMemoryChoice c) {
    while (c.scale > kLeastScale && !HeatMemoryFits(limit, c)) c.scale -= kScaleStep;
    return (int)c.scale;
}

// Whether the game can run at all, with everything at its lowest and the textures' room given up.
static inline bool HeatMemoryEnough(double limit) {
    const struct HeatMemoryChoice least = {false, kLeastScale, 0};
    return HeatMemoryNeeded(least) - kMemoryCanShrink <= limit;
}
