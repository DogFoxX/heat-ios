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
// The ground: how many triangles a piece of it has along a side before the graphics chip divides them, and how far away
// the finer pieces begin. 6 and 1: as on the PS4. Any thread, any time.
void HeatGameSetTerrain(int faces, double detail);
// The size in pixels of the tiles for which the game finds the lights that reach them: 16, as on the PS4, or 32. Any
// thread, any time.
void HeatGameSetLighting(int tile);

// How far away grass and bushes are drawn, of the PS4's distance. Any thread, any time.
void HeatGameSetPlants(double distance);

// How far away scenery is drawn, of the PS4's distance; the smaller an object is, the sooner it is left out. Cars, roads
// and hills stay. 1: as on the PS4. Any thread, any time.
void HeatGameSetDrawDistance(double distance);

// The size of the shadow maps, of the PS4's. 1: as on the PS4. At night seen at once, by day when the world is loaded the
// next time. Any thread, any time.
void HeatGameSetShadows(double scale);
// Soft shadows where things meet; smoke, sparks and lens flares; what is done to the finished picture; blur out of focus.
// 0: as on the PS4, 1: medium, 2: low, for the first and the last one off. Any thread, any time.
void HeatGameSetOcclusion(int lowered);
void HeatGameSetEffects(int lowered);
void HeatGameSetPostProcess(int lowered);
void HeatGameSetDepthOfField(int lowered);
// 1: as on the PS4, 0: none. Any thread, any time.
void HeatGameSetMotionBlur(int on);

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
