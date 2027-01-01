// What we change in the game itself, each through its own settings and methods.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Percent of 1920x1080 that the game draws its world at; the menus stay sharp. Any thread, any time.
void HeatGameSetScale(double percent);

// How the game smooths edges, by its own name for it: "TemporalAA" (as on the PS4), "Smaa1x", "FxaaHigh", "None" ...
// The text must stay. Any thread, any time.
void HeatGameSetAntiAliasing(const char *mode);

// The size of what cars and wet roads reflect of the world: so many pixels for each side of the cube around the car.
// 256: as on the PS4. Flat mirrors get smaller with it. Any thread, any time.
void HeatGameSetReflections(int size);
// How detailed objects are for their size on the screen. 1: as on the PS4. Any thread, any time.
void HeatGameSetGeometry(double detail);

// How long the game's job threads look for more work before they sleep. 250: as on the PS4. Any thread, any time.
void HeatGameSetJobWait(double microseconds);

// Percent of the PS4's size for the pool that the game loads textures into. Before the game starts: it makes the
// pool soon after. With 50 a race runs, with 35 it never starts (docs/RUNTIME.md, "Memory by setting").
void HeatGameSetTexturePool(int percent);

// What does one of the driving actions of controls.h: HeatGameSetControl("engineOff", "l1+square"); "": nothing does.
// Any thread, any time.
void HeatGameSetControl(const char *action, const char *control);

#ifdef __cplusplus
} // extern "C"

namespace game {

// Once, when the image is in memory and before the game runs.
void Install();
// From the game's thread that ends a frame.
void FrameEnds();

} // namespace game
#endif
