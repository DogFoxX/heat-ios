#import <Foundation/Foundation.h>

// The app's settings, in Documents/settings.json. These are the ones for everybody who plays on this
// phone; what a profile has of its own (Game, Controls, Cheats) will be kept with the profile.
//
// As in ProStreet: the file has every setting, also those at their defaults, and is written at the first start and
// with each change; a slider's once it is let go. The launcher only saves, and the game gets them when it
// starts. The in-game menu saves and applies at once (Game.m, apply:).
//
// Every value is a text out of a fixed list, so that a file with something else in it does no harm.
// Only HeatOverlayPlaceSetting and HeatHiddenMetricsSetting are free; what reads them checks them.

extern NSString *const HeatLogLevelSetting;       // "normal", "off", "debug"
extern NSString *const HeatRenderScaleSetting;    // "25" to "200" percent of the game's own size, in steps of 5
extern NSString *const HeatTextureQualitySetting; // "normal" (as the PS4), "medium": half the room for them; from the next start
extern NSString *const HeatAntiAliasingSetting;   // "taa" (as the PS4), "smaa", "fxaa", "off"
extern NSString *const HeatAnisotropySetting;     // "game" (2 for some textures, 4 for others), "off", "2", "4", "8", "16"
extern NSString *const HeatGeometrySetting;       // "normal" (as the PS4), "medium", "low": how detailed objects are
extern NSString *const HeatReflectionsSetting;    // "normal" (as the PS4), "medium", "low": how sharp they are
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
NSString *HeatAntiAliasingName(NSString *mode);
NSString *HeatAnisotropyName(NSString *most);
NSString *HeatReflectionsName(NSString *quality);
extern NSString *const HeatReflectionsHelp;
NSString *HeatGeometryName(NSString *quality);
extern NSString *const HeatGeometryHelp;
NSString *HeatTextureQualityName(NSString *quality);
NSString *HeatTextureQualityHelp(void);
// Tells the game and the renderer.
void HeatApplyAntiAliasing(void);
void HeatApplyAnisotropy(void);
void HeatApplyReflections(void);
void HeatApplyGeometry(void);
void HeatApplyPacing(void);
void HeatStartTextures(void); // when the game starts and before its scale is set
void HeatEndTextures(void);   // when it has ended
BOOL HeatCanMatchRefresh(void); // this screen has 120 Hz
BOOL HeatMatchesRefresh(void);  // it is on, too

NSArray<NSString *> *HeatOverlayMetrics(void);
BOOL HeatOverlayShows(NSString *metric); // in the mode that is chosen
