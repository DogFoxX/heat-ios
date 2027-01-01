#import <Foundation/Foundation.h>

// The app's settings. Display, Performance and System are for everybody who plays on this phone, in
// Documents/settings.json; Game, Controls and Cheats are the profile's, in settings.json in its folder.
//
// As in ProStreet: the file has every setting, also those at their defaults, and is written at the first start and
// with each change; a slider's once it is let go. The launcher only saves, and the game gets them when it
// starts. The in-game menu saves and applies at once (Game.m, apply:).
//
// Every value is a text out of a fixed list, so that a file with something else in it does no harm.
// Only HeatOverlayPlaceSetting and HeatHiddenMetricsSetting are free; what reads them checks them.

extern NSString *const HeatLogLevelSetting;       // "normal", "off", "debug"
extern NSString *const HeatRenderScaleSetting;    // "25" to "200" percent of the game's own size, in steps of 5
extern NSString *const HeatGraphicsPresetSetting; // "optimized", "balanced", "normal" (as the PS4), "custom": each of the next as chosen
extern NSString *const HeatTextureQualitySetting; // "normal" (as the PS4), "medium": half the room for them; from the next start
extern NSString *const HeatAntiAliasingSetting;   // "taa" (as the PS4), "smaa", "fxaa", "off"
extern NSString *const HeatAnisotropySetting;     // "game" (2 for some textures, 4 for others), "off", "2", "4", "8", "16"
extern NSString *const HeatGeometrySetting;       // "normal" (as the PS4), "medium", "low": how detailed objects are
extern NSString *const HeatTerrainSetting;        // "normal" (as the PS4), "medium", "low": how detailed the ground is
extern NSString *const HeatDrawDistanceSetting;   // "normal" (as the PS4), "medium", "low": how far away scenery is drawn
extern NSString *const HeatShadowsSetting;        // percent of the size of the PS4's shadow maps: "100", "75", "50", "25"
extern NSString *const HeatLightingSetting;       // "normal" (as the PS4), "medium": how finely lights are sorted
extern NSString *const HeatOcclusionSetting;      // "normal" (as the PS4), "medium", "off": soft shadows where things meet
extern NSString *const HeatEffectsSetting;        // "normal" (as the PS4), "medium", "low": smoke, sparks and lens flares
extern NSString *const HeatPostProcessSetting;    // "normal" (as the PS4), "medium", "low": what is done to the finished picture
extern NSString *const HeatReflectionsSetting;    // "normal" (as the PS4), "medium", "low": how sharp they are
// No preset's:
extern NSString *const HeatMotionBlurSetting;     // on, off
extern NSString *const HeatDepthOfFieldSetting;   // "normal" (as the PS4), "medium", "off": blur out of focus
extern NSString *const HeatUpscalingSetting;      // "off", "on"
extern NSString *const HeatFrameRateSetting;      // "30": the game's own, the only one so far
extern NSString *const HeatMatchRefreshSetting;   // "off", "on": the screen refreshes as often as the game draws
extern NSString *const HeatFrameBufferSetting;    // "off", "on"
extern NSString *const HeatTripleBufferSetting;   // "off", "on": counts only with the frame buffer on
extern NSString *const HeatHoldFramesSetting;     // "off", "on"
extern NSString *const HeatUpscalingTargetSetting; // "native", "quality", "balanced", "performance", "ultra"
extern NSString *const HeatFpsCounterSetting;     // "off", "on": shown only while the overlay is off
extern NSString *const HeatOverlaySetting;        // "off", "minimal", "detailed", "custom"
extern NSString *const HeatOverlayCornerSetting;  // "left", "right"
extern NSString *const HeatOverlayOpacitySetting; // "5" to "100", in steps of 5
extern NSString *const HeatOverlayPlaceSetting;   // where it was dragged to, "x y" in points; "": in its corner
extern NSString *const HeatHiddenMetricsSetting;  // the ones "custom" leaves out, separated by commas

// The profile's:
extern NSString *const HeatRumbleSetting;         // "off", "on"
extern NSString *const HeatRumbleStrengthSetting; // "0" to "16" in steps of 0.5; 1: as the game has it
extern NSString *const HeatLeftDeadzoneSetting;   // "default" (the game's own), "off", "5" to "50" percent
extern NSString *const HeatRightDeadzoneSetting;
// What a driving action is on (Remap.h): "control.accelerate" and so on.

NSArray<NSString *> *HeatSettingValues(NSString *name); // in the order they are shown; nil: free
NSString *HeatSetting(NSString *name);
void HeatSetSetting(NSString *name, NSString *value);  // and saves
void HeatMoveSetting(NSString *name, NSString *value); // while a slider moves: HeatSaveSettings() when it is let go
void HeatSaveSettings(void);
void HeatResetSettings(void);

static inline BOOL HeatSettingIsOn(NSString *name) { return [HeatSetting(name) isEqualToString:@"on"]; }

#pragma mark - What follows from them

BOOL HeatCanUpscale(void);   // this phone has MetalFX
BOOL HeatUpscales(void);     // it is on, too
// Settings that take memory (docs/DESIGN.md). What was chosen stays saved; these say what the game gets, which is
// less where iOS does not give the app enough. While the game runs, its textures stay as they were at its start.
double HeatRenderScale(void);
int HeatMostRenderScale(void);      // that can be chosen beside the other settings
NSString *HeatTextureQuality(void); // from the next start
BOOL HeatChoiceFits(NSString *name, NSString *value); // beside the other settings; YES for those that take no memory
double HeatDrawnScale(void); // percent the game is drawn at: HeatRenderScale(), smaller by the upscaling's target
NSString *HeatSizeAtScale(double percent); // "1920×1080 (Game)"
NSString *HeatRenderScaleHelp(void);
NSString *HeatUpscalingTargetName(NSString *target);
// The settings that a graphics preset sets, in the order they are shown. What is chosen for Custom stays saved
// with another preset, as in ProStreet.
NSArray<NSString *> *HeatPresetSettings(void);
NSString *HeatGraphics(NSString *setting); // what the preset says; with Custom, and for settings of no preset, what was chosen
NSString *HeatPresetName(NSString *preset);
// For those and the depth of field:
NSString *HeatGraphicsTitle(NSString *setting);
NSString *HeatGraphicsHelp(NSString *setting); // nil: none
NSString *HeatGraphicsName(NSString *setting, NSString *value);
NSString *HeatDeadzoneName(NSString *zone);
NSString *HeatRumbleStrengthText(int halves); // 3: "1.5"
// Tells the game and the renderer.
void HeatApplyGraphics(NSString *setting); // one of a preset's, or the depth of field
void HeatApplyPreset(void);               // all of a preset's. The textures are for the next start
void HeatApplyMotionBlur(void);
void HeatApplyPacing(void);
void HeatApplyRumble(void);
void HeatApplyDeadzones(void);
void HeatApplyButtonIcons(void); // in the game: Xbox's or PlayStation's, by the controller used last
void HeatStartTextures(void); // when the game starts and before its scale is set
void HeatEndTextures(void);   // when it has ended
BOOL HeatCanMatchRefresh(void); // this screen has 120 Hz
BOOL HeatMatchesRefresh(void);  // it is on, too

NSArray<NSString *> *HeatOverlayMetrics(void);
BOOL HeatOverlayShows(NSString *metric); // in the mode that is chosen
