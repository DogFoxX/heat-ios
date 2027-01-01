#import "Store.h"
#import "Controller.h"
#import "PadNav.h"
#import "Profiles.h"
#import "Remap.h"
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <UIKit/UIKit.h>
#include "../runtime/game/game.h"
#include "../runtime/gpu/graphics_settings.h"
#include "../runtime/core/log.h"
#include "../runtime/core/memory_limit.h"
#include "../runtime/core/memory_rule.h"
#include "../runtime/video/screen.h"

NSString *const HeatLogLevelSetting = @"logLevel";
NSString *const HeatRenderScaleSetting = @"renderScale";
NSString *const HeatGraphicsPresetSetting = @"graphicsPreset";
NSString *const HeatTextureQualitySetting = @"textureQuality";
NSString *const HeatAntiAliasingSetting = @"antiAliasing";
NSString *const HeatAnisotropySetting = @"anisotropicFiltering";
NSString *const HeatGeometrySetting = @"geometryDetail";
NSString *const HeatTerrainSetting = @"terrainDetail";
NSString *const HeatDrawDistanceSetting = @"drawDistance";
NSString *const HeatShadowsSetting = @"shadowMapScale";
NSString *const HeatLightingSetting = @"lightingQuality";
NSString *const HeatOcclusionSetting = @"ambientOcclusion";
NSString *const HeatEffectsSetting = @"effectsDetail";
NSString *const HeatPostProcessSetting = @"postProcessQuality";
NSString *const HeatDepthOfFieldSetting = @"depthOfField";
NSString *const HeatMotionBlurSetting = @"motionBlur";
NSString *const HeatReflectionsSetting = @"reflectionQuality";
NSString *const HeatUpscalingSetting = @"upscaling";
NSString *const HeatUpscalingTargetSetting = @"upscalingTarget";
NSString *const HeatFrameRateSetting = @"frameRate";
NSString *const HeatMatchRefreshSetting = @"matchRefresh";
NSString *const HeatFrameBufferSetting = @"frameBuffer";
NSString *const HeatTripleBufferSetting = @"tripleBuffer";
NSString *const HeatHoldFramesSetting = @"holdLateFrames";
NSString *const HeatFpsCounterSetting = @"fpsCounter";
NSString *const HeatOverlaySetting = @"overlay";
NSString *const HeatOverlayCornerSetting = @"overlayCorner";
NSString *const HeatOverlayOpacitySetting = @"overlayOpacity";
NSString *const HeatOverlayPlaceSetting = @"overlayPlace";
NSString *const HeatHiddenMetricsSetting = @"hiddenOverlayMetrics";

NSString *const HeatRumbleSetting = @"rumble";
NSString *const HeatRumbleStrengthSetting = @"rumbleStrength";
NSString *const HeatLeftDeadzoneSetting = @"leftStickDeadzone";
NSString *const HeatRightDeadzoneSetting = @"rightStickDeadzone";

static NSArray<NSString *> *Steps(int from, int to) {
    NSMutableArray<NSString *> *values = [NSMutableArray array];
    for (int value = from; value <= to; value += 5) [values addObject:@(value).stringValue];
    return values;
}

static NSDictionary<NSString *, NSArray<NSString *> *> *All(void) {
    static NSDictionary *all;
    if (!all) {
        NSMutableArray<NSString *> *strengths = [NSMutableArray array];
        for (int halves = 0; halves <= 32; halves++) [strengths addObject:HeatRumbleStrengthText(halves)];
        NSArray<NSString *> *zones = [@[@"default", @"off"] arrayByAddingObjectsFromArray:Steps(5, 50)];
        NSMutableDictionary *every = [@{HeatLogLevelSetting: @[@"off", @"normal", @"debug"],
                HeatRenderScaleSetting: Steps(25, 200),
                HeatGraphicsPresetSetting: @[@"optimized", @"balanced", @"normal", @"custom"],
                HeatTextureQualitySetting: @[@"normal", @"medium"],
                HeatAntiAliasingSetting: @[@"off", @"fxaa", @"taa", @"smaa"],
                HeatAnisotropySetting: @[@"off", @"game", @"2", @"4", @"8", @"16"],
                HeatReflectionsSetting: @[@"normal", @"medium", @"low"],
                HeatGeometrySetting: @[@"normal", @"medium", @"low"],
                HeatTerrainSetting: @[@"normal", @"medium", @"low"],
                HeatDrawDistanceSetting: @[@"normal", @"medium", @"low"],
                HeatShadowsSetting: @[@"100", @"75", @"50", @"25"],
                HeatLightingSetting: @[@"normal", @"medium"],
                HeatOcclusionSetting: @[@"normal", @"medium", @"off"],
                HeatEffectsSetting: @[@"normal", @"medium", @"low"],
                HeatPostProcessSetting: @[@"normal", @"medium", @"low"],
                HeatDepthOfFieldSetting: @[@"normal", @"medium", @"off"],
                HeatMotionBlurSetting: @[@"off", @"on"],
                HeatUpscalingSetting: @[@"off", @"on"],
                HeatUpscalingTargetSetting: @[@"native", @"quality", @"balanced", @"performance", @"ultra"],
                HeatFrameRateSetting: @[@"30"],
                HeatMatchRefreshSetting: @[@"off", @"on"],
                HeatFrameBufferSetting: @[@"off", @"on"],
                HeatTripleBufferSetting: @[@"off", @"on"],
                HeatHoldFramesSetting: @[@"off", @"on"],
                HeatFpsCounterSetting: @[@"off", @"on"],
                HeatOverlaySetting: @[@"off", @"minimal", @"detailed", @"custom"],
                HeatOverlayCornerSetting: @[@"left", @"right"],
                HeatOverlayOpacitySetting: Steps(5, 100),
                HeatRumbleSetting: @[@"off", @"on"],
                HeatRumbleStrengthSetting: strengths,
                HeatLeftDeadzoneSetting: zones,
                HeatRightDeadzoneSetting: zones} mutableCopy];
        [every addEntriesFromDictionary:HeatControlValues()];
        all = every;
    }
    return all;
}

static double UpscalingFactor(NSString *target) { // the usual ones, each way
    return [@{@"native": @1, @"quality": @1.5, @"balanced": @1.7, @"performance": @2, @"ultra": @3}[target] doubleValue];
}

static NSDictionary<NSString *, NSString *> *Defaults(void) {
    static NSDictionary *defaults;
    if (!defaults) {
        // The highest that fits beside the other defaults.
        const struct HeatMemoryChoice all = {true, 100, HeatCanUpscale() ? UpscalingFactor(@"quality") : 0};
        defaults = @{HeatLogLevelSetting: @"normal",
                     HeatRenderScaleSetting: @"100",
                     HeatGraphicsPresetSetting: @"normal",
                     HeatTextureQualitySetting: HeatMemoryFits(HeatMemoryLimit(), all) ? @"normal" : @"medium",
                     HeatAntiAliasingSetting: @"taa",
                     HeatAnisotropySetting: @"game",
                     HeatReflectionsSetting: @"normal",
                     HeatGeometrySetting: @"normal",
                     HeatTerrainSetting: @"normal",
                     HeatDrawDistanceSetting: @"normal",
                     HeatShadowsSetting: @"100",
                     HeatLightingSetting: @"normal",
                     HeatOcclusionSetting: @"normal",
                     HeatEffectsSetting: @"normal",
                     HeatPostProcessSetting: @"normal",
                     HeatDepthOfFieldSetting: @"normal",
                     HeatMotionBlurSetting: @"on",
                     // Without the upscaling the graphics chip is too slow for 30 frames a second.
                     HeatUpscalingSetting: @"on",
                     HeatUpscalingTargetSetting: @"quality",
                     HeatFrameRateSetting: @"30",
                     HeatMatchRefreshSetting: @"off",
                     HeatFrameBufferSetting: @"off",
                     HeatTripleBufferSetting: @"off",
                     HeatHoldFramesSetting: @"off",
                     HeatFpsCounterSetting: @"off",
                     HeatOverlaySetting: @"off",
                     HeatOverlayCornerSetting: @"left",
                     HeatOverlayOpacitySetting: @"75",
                     HeatOverlayPlaceSetting: @"",
                     HeatHiddenMetricsSetting: @""};
    }
    return defaults;
}

// Those each profile has of its own: Game, Controls and Cheats. One that comes goes in here and into All(), and
// needs nothing else.
static NSDictionary<NSString *, NSString *> *ProfileDefaults(void) {
    static NSDictionary *defaults;
    if (!defaults) {
        NSMutableDictionary *every = [@{HeatRumbleSetting: @"on",
                                        HeatRumbleStrengthSetting: @"1",
                                        HeatLeftDeadzoneSetting: @"default",
                                        HeatRightDeadzoneSetting: @"default"} mutableCopy];
        [every addEntriesFromDictionary:HeatControlDefaults()];
        defaults = every;
    }
    return defaults;
}

static BOOL Allowed(NSString *name, id value) {
    if (![value isKindOfClass:NSString.class] || (!Defaults()[name] && !ProfileDefaults()[name])) return NO;
    NSArray<NSString *> *values = HeatSettingValues(name);
    return !values || [values containsObject:value];
}

typedef NSMutableDictionary<NSString *, NSString *> HeatValues;

static void Write(NSString *file, HeatValues *settings) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:settings options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                     error:nil];
    NSError *error = nil;
    if (![data writeToFile:file options:NSDataWritingAtomic error:&error])
        HeatLog("settings", "not saved: %s", error.localizedDescription.UTF8String);
}

// All of a file's; what isn't in it or not allowed is at its default. Written if it isn't there.
static HeatValues *Read(NSString *file, NSDictionary<NSString *, NSString *> *defaults) {
    HeatValues *settings = [defaults mutableCopy];
    NSData *data = [NSData dataWithContentsOfFile:file];
    id saved = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if ([saved isKindOfClass:NSDictionary.class]) {
        for (NSString *name in defaults)
            if (Allowed(name, saved[name])) settings[name] = saved[name];
        // A file from before there were presets: what was chosen in it goes on.
        if (defaults[HeatGraphicsPresetSetting] && !saved[HeatGraphicsPresetSetting])
            for (NSString *name in HeatPresetSettings())
                if (![settings[name] isEqualToString:defaults[name]]) settings[HeatGraphicsPresetSetting] = @"custom";
    } else {
        Write(file, settings);
    }
    return settings;
}

static NSString *File(void) {
    return [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject
        stringByAppendingPathComponent:@"settings.json"];
}

// Those for everybody; main thread, as the next.
static HeatValues *Shared(void) {
    static HeatValues *settings;
    if (!settings) settings = Read(File(), Defaults());
    return settings;
}

// Those of the profile that plays, in its folder. Without a profile they are at their defaults and not kept.
static NSString *own_file;
static HeatValues *Own(void) {
    static HeatValues *settings;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        [NSNotificationCenter.defaultCenter addObserverForName:HeatProfileChanged object:nil queue:nil usingBlock:^(NSNotification *note) { settings = nil; }];
    });
    if (settings) return settings;
    own_file = [HeatActiveProfile().folder stringByAppendingPathComponent:@"settings.json"];
    settings = own_file ? Read(own_file, ProfileDefaults()) : [ProfileDefaults() mutableCopy];
    return settings;
}

static HeatValues *HolderOf(NSString *name) { return ProfileDefaults()[name] ? Own() : Shared(); }

NSArray<NSString *> *HeatSettingValues(NSString *name) { return All()[name]; }

NSString *HeatSetting(NSString *name) { return HolderOf(name)[name]; }

void HeatMoveSetting(NSString *name, NSString *value) {
    if (Allowed(name, value)) HolderOf(name)[name] = value;
}

void HeatSaveSettings(void) {
    Write(File(), Shared());
    HeatValues *own = Own();
    if (own_file) Write(own_file, own);
}

void HeatSetSetting(NSString *name, NSString *value) {
    if (!Allowed(name, value) || [value isEqualToString:HeatSetting(name)]) return;
    HeatMoveSetting(name, value);
    HeatSaveSettings();
    HeatLog("settings", "%s: %s", name.UTF8String, value.UTF8String);
}

void HeatResetSettings(void) {
    [Shared() setDictionary:Defaults()];
    [Own() setDictionary:ProfileDefaults()];
    HeatSaveSettings();
    HeatLog("settings", "all back to their defaults");
}

#pragma mark - What follows from them

NSString *HeatRumbleStrengthText(int halves) { return [NSString stringWithFormat:@"%g", halves / 2.0]; }

NSString *HeatDeadzoneName(NSString *zone) {
    return @{@"default": @"Default", @"off": @"Off"}[zone] ?: [zone stringByAppendingString:@"%"];
}

void HeatApplyRumble(void) {
    HeatSetRumble(HeatSettingIsOn(HeatRumbleSetting) ? HeatSetting(HeatRumbleStrengthSetting).floatValue : 0);
}

void HeatApplyDeadzones(void) {
    float (^zone)(NSString *) = ^(NSString *setting) {
        return [HeatSetting(setting) isEqualToString:@"default"] ? -1.f : HeatSetting(setting).floatValue / 100; // "off": 0
    };
    HeatSetDeadzones(zone(HeatLeftDeadzoneSetting), zone(HeatRightDeadzoneSetting));
}

void HeatApplyButtonIcons(void) {
    static NSData *xbox;
    if (!xbox) {
        xbox = [NSData dataWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"xbox-buttons" ofType:@"bin"]];
        if (!xbox) HeatLog("app", "the pictures of Xbox's buttons are missing");
    }
    HeatGraphicsSetButtonIcons(HeatPadIsPlayStation() ? NULL : xbox.bytes, xbox.length);
}

BOOL HeatCanUpscale(void) {
    static BOOL can;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        can = device && [MTLFXSpatialScalerDescriptor supportsDevice:device];
    });
    return can;
}

BOOL HeatUpscales(void) { return HeatSettingIsOn(HeatUpscalingSetting) && HeatCanUpscale(); }

static BOOL game_runs, game_has_full_textures;

static struct HeatMemoryChoice Chosen(BOOL full_textures) {
    return (struct HeatMemoryChoice){full_textures, HeatSetting(HeatRenderScaleSetting).doubleValue,
                                     HeatUpscales() ? UpscalingFactor(HeatSetting(HeatUpscalingTargetSetting)) : 0};
}

NSString *HeatTextureQuality(void) {
    NSString *chosen = HeatGraphics(HeatTextureQualitySetting);
    return [chosen isEqualToString:@"normal"] && !HeatChoiceFits(HeatTextureQualitySetting, chosen) ? @"medium" : chosen;
}

static BOOL FullTextures(void) { return game_runs ? game_has_full_textures : [HeatTextureQuality() isEqualToString:@"normal"]; }

double HeatRenderScale(void) { return HeatMemoryScale(HeatMemoryLimit(), Chosen(FullTextures())); }

int HeatMostRenderScale(void) {
    struct HeatMemoryChoice most = Chosen(FullTextures());
    most.scale = [HeatSettingValues(HeatRenderScaleSetting).lastObject doubleValue];
    return HeatMemoryScale(HeatMemoryLimit(), most);
}

BOOL HeatChoiceFits(NSString *name, NSString *value) {
    struct HeatMemoryChoice choice;
    if ([name isEqualToString:HeatTextureQualitySetting]) {
        choice = Chosen([value isEqualToString:@"normal"]);
        if (!choice.full_textures) return YES; // the lowest there is
    } else if ([name isEqualToString:HeatUpscalingTargetSetting]) {
        choice = Chosen(FullTextures());
        choice.scale = HeatRenderScale();
        choice.upscaling = UpscalingFactor(value);
    } else {
        return YES;
    }
    return HeatMemoryFits(HeatMemoryLimit(), choice);
}

double HeatDrawnScale(void) {
    struct HeatMemoryChoice choice = Chosen(FullTextures());
    choice.scale = HeatRenderScale();
    return HeatMemoryDrawn(choice);
}

NSString *HeatSizeAtScale(double percent) {
    return [NSString stringWithFormat:@"%ld×%ld%@", lround(1920 * percent / 100), lround(1080 * percent / 100),
                                      percent == 100 ? @" (Game)" : @""];
}

NSString *HeatRenderScaleHelp(void) {
    return [HeatUpscales() ? @"Upscaled resolution: " : @"Internal resolution: "
        stringByAppendingString:HeatSizeAtScale(HeatRenderScale())];
}

NSString *HeatUpscalingTargetName(NSString *target) {
    return @{@"native": @"Native", @"quality": @"Quality", @"balanced": @"Balanced", @"performance": @"Performance",
             @"ultra": @"Ultra Performance"}[target] ?: target;
}

void HeatStartTextures(void) {
    NSString *chosen = HeatGraphics(HeatTextureQualitySetting), *gets = HeatTextureQuality();
    game_has_full_textures = [gets isEqualToString:@"normal"];
    game_runs = YES;
    HeatGameSetTexturePool(game_has_full_textures ? 100 : 50);
    const double scale = HeatRenderScale(), chosen_scale = HeatSetting(HeatRenderScaleSetting).doubleValue;
    struct HeatMemoryChoice choice = Chosen(game_has_full_textures);
    choice.scale = scale;
    HeatLog("settings", "textures: %s, drawn at %.0f %%: up to %.0f MiB of the %d that iOS gives the app", gets.UTF8String, HeatDrawnScale(),
            HeatMemoryNeeded(choice), HeatMemoryLimit());
    if (![gets isEqualToString:chosen]) HeatLog("settings", "textureQuality %s needs more memory: %s", chosen.UTF8String, gets.UTF8String);
    if (scale != chosen_scale) HeatLog("settings", "renderScale %.0f needs more memory: %.0f", chosen_scale, scale);
}

void HeatEndTextures(void) { game_runs = NO; }

static void ApplyAntiAliasing(void) {
    NSString *mode = HeatGraphics(HeatAntiAliasingSetting);
    HeatGameSetAntiAliasing([mode isEqualToString:@"off"] ? "None" : [mode isEqualToString:@"fxaa"] ? "FxaaHigh"
                            : [mode isEqualToString:@"smaa"] ? "Smaa1x" : "TemporalAA");
}

static void ApplyAnisotropy(void) {
    NSString *most = HeatGraphics(HeatAnisotropySetting);
    HeatGraphicsSetAnisotropy([most isEqualToString:@"off"] ? 1 : most.intValue); // "game" is no number: 0
}

static void ApplyReflections(void) {
    NSString *quality = HeatGraphics(HeatReflectionsSetting);
    HeatGameSetReflections([quality isEqualToString:@"low"] ? 64 : [quality isEqualToString:@"medium"] ? 128 : 256);
}

static void ApplyGeometry(void) {
    NSString *quality = HeatGraphics(HeatGeometrySetting);
    HeatGameSetGeometry([quality isEqualToString:@"low"] ? 0.25 : [quality isEqualToString:@"medium"] ? 0.5 : 1);
}

static void ApplyTerrain(void) {
    NSString *quality = HeatGraphics(HeatTerrainSetting);
    const BOOL low = [quality isEqualToString:@"low"];
    const BOOL medium = [quality isEqualToString:@"medium"];
    HeatGameSetTerrain(low || medium ? 4 : 6, low ? 0.5 : 1);
}

static void ApplyDrawDistance(void) {
    NSString *quality = HeatGraphics(HeatDrawDistanceSetting);
    const double distance = [quality isEqualToString:@"low"] ? 0.25 : [quality isEqualToString:@"medium"] ? 0.5 : 1;
    HeatGameSetDrawDistance(distance);
    HeatGameSetPlants(distance);
}

static void ApplyShadows(void) { HeatGameSetShadows(HeatGraphics(HeatShadowsSetting).doubleValue / 100); }

static void ApplyLighting(void) {
    HeatGameSetLighting([HeatGraphics(HeatLightingSetting) isEqualToString:@"medium"] ? 32 : 16);
}

// 0: as on the PS4, 1: medium, 2: low or off
static int Lowered(NSString *setting) {
    NSString *quality = HeatGraphics(setting);
    return [quality isEqualToString:@"normal"] ? 0 : [quality isEqualToString:@"medium"] ? 1 : 2;
}

static void ApplyOcclusion(void) { HeatGameSetOcclusion(Lowered(HeatOcclusionSetting)); }
static void ApplyEffects(void) { HeatGameSetEffects(Lowered(HeatEffectsSetting)); }
static void ApplyPostProcess(void) { HeatGameSetPostProcess(Lowered(HeatPostProcessSetting)); }
static void ApplyDepthOfField(void) { HeatGameSetDepthOfField(Lowered(HeatDepthOfFieldSetting)); }

#pragma mark - Graphics presets

// Normal is the PS4's. What the others save, and why they set what they do: docs/RUNTIME.md, "Graphics presets".
static const struct Graphic {
    NSString *const *setting;
    __unsafe_unretained NSString *title, *optimized, *balanced, *normal, *help;
    void (*apply)(void); // NULL: when the game starts
} kGraphics[] = {
    {&HeatTextureQualitySetting, @"Texture Quality", @"medium", @"medium", @"normal",
     @"How much room the game has for textures. Medium: half as much, so some may look softer. Reduces RAM usage. "
     @"Applies when the game starts", NULL},
    {&HeatAntiAliasingSetting, @"Anti-Aliasing", @"fxaa", @"taa", @"taa", nil, ApplyAntiAliasing},
    {&HeatAnisotropySetting, @"Anisotropic Filtering", @"2", @"game", @"game", nil, ApplyAnisotropy},
    {&HeatReflectionsSetting, @"Reflection Quality", @"low", @"medium", @"normal",
     @"How sharp the reflections on cars and wet roads are. Medium: half the resolution, Low: a quarter. "
     @"Both reduce battery usage and heat", ApplyReflections},
    {&HeatGeometrySetting, @"Level of Detail", @"medium", @"medium", @"normal",
     @"How detailed cars, buildings and other objects are, near and far. Medium and Low reduce battery usage and heat", ApplyGeometry},
    {&HeatTerrainSetting, @"Terrain Quality", @"low", @"medium", @"normal",
     @"How detailed the ground is. Medium and Low reduce battery usage and heat", ApplyTerrain},
    {&HeatDrawDistanceSetting, @"Draw Distance", @"medium", @"normal", @"normal",
     @"How far away trees, bushes, grass, barriers and other scenery are drawn. Cars, roads, hills and large buildings "
     @"stay. Medium and Low reduce battery usage and heat", ApplyDrawDistance},
    {&HeatShadowsSetting, @"Shadow Map Scale", @"50", @"75", @"100",
     @"How sharp shadows are. Less reduces RAM usage, battery usage and heat. Shadows by day change when the game next loads the world", ApplyShadows},
    {&HeatLightingSetting, @"Lighting Quality", @"medium", @"medium", @"normal",
     @"How finely the game sorts lights over the picture. Medium: in larger blocks, which should look the same. "
     @"Reduces battery usage and heat", ApplyLighting},
    {&HeatOcclusionSetting, @"Ambient Occlusion", @"off", @"normal", @"normal",
     @"Soft shadows where things meet, such as under cars. Medium: not smoothed, so they may look grainy. "
     @"Medium and Off reduce battery usage and heat", ApplyOcclusion},
    {&HeatEffectsSetting, @"Effects Detail", @"medium", @"medium", @"normal",
     @"Lens flares, smoke, sparks and the like. Medium: without lens flares. Low: also without smoke, sparks and other particles. "
     @"Both reduce battery usage and heat", ApplyEffects},
    {&HeatPostProcessSetting, @"Post Process Quality", @"medium", @"medium", @"normal",
     @"What is done to the finished picture. Medium: without the extra sharpening. Low: also without reflections of what is on "
     @"the screen, such as on wet roads. Both reduce battery usage and heat", ApplyPostProcess},
    // The last one is no preset's.
    {&HeatDepthOfFieldSetting, @"Depth of Field", nil, nil, nil,
     @"Blurs what is out of focus where a scene asks for it. Medium: a simpler blur", ApplyDepthOfField},
};

static const struct Graphic *Find(NSString *setting) {
    for (size_t i = 0; i < sizeof kGraphics / sizeof *kGraphics; i++)
        if ([*kGraphics[i].setting isEqualToString:setting]) return &kGraphics[i];
    return NULL;
}

NSArray<NSString *> *HeatPresetSettings(void) {
    static NSArray *settings;
    if (!settings) {
        NSMutableArray<NSString *> *every = [NSMutableArray array];
        for (size_t i = 0; i < sizeof kGraphics / sizeof *kGraphics; i++)
            if (kGraphics[i].normal) [every addObject:*kGraphics[i].setting];
        settings = every;
    }
    return settings;
}

NSString *HeatGraphics(NSString *setting) {
    const struct Graphic *graphic = Find(setting);
    NSString *preset = HeatSetting(HeatGraphicsPresetSetting);
    if (!graphic || !graphic->normal || [preset isEqualToString:@"custom"]) return HeatSetting(setting);
    return [preset isEqualToString:@"optimized"] ? graphic->optimized : [preset isEqualToString:@"balanced"] ? graphic->balanced : graphic->normal;
}

NSString *HeatPresetName(NSString *preset) {
    return [preset isEqualToString:@"normal"] ? @"Normal (Game)" : preset.capitalizedString;
}

NSString *HeatGraphicsTitle(NSString *setting) { return Find(setting)->title; }

NSString *HeatGraphicsHelp(NSString *setting) {
    NSString *help = Find(setting)->help;
    if (![setting isEqualToString:HeatTextureQualitySetting] || HeatChoiceFits(setting, @"normal")) return help;
    return [help stringByAppendingString:@". Normal needs more memory than iOS gives Heat at this resolution"];
}

NSString *HeatGraphicsName(NSString *setting, NSString *value) {
    if ([setting isEqualToString:HeatShadowsSetting])
        return [value stringByAppendingString:[value isEqualToString:@"100"] ? @"% (Game)" : @"%"];
    return @{@"normal": @"Normal (Game)", @"taa": @"TAA (Game)", @"fxaa": @"FXAA", @"smaa": @"SMAA", @"game": @"2x/4x (Game)", @"2": @"2x",
             @"4": @"4x", @"8": @"8x", @"16": @"16x"}[value] ?: value.capitalizedString;
}

void HeatApplyGraphics(NSString *setting) {
    const struct Graphic *graphic = Find(setting);
    if (graphic && graphic->apply) graphic->apply();
}

void HeatApplyPreset(void) {
    NSMutableString *values = [NSMutableString string];
    for (NSString *setting in HeatPresetSettings()) {
        [values appendFormat:@" %@ %@", setting, HeatGraphics(setting)];
        HeatApplyGraphics(setting);
    }
    HeatLog("settings", "graphics %s:%s", HeatSetting(HeatGraphicsPresetSetting).UTF8String, values.UTF8String);
}

void HeatApplyMotionBlur(void) { HeatGameSetMotionBlur(HeatSettingIsOn(HeatMotionBlurSetting)); }

void HeatApplyPacing(void) {
    HeatScreenSetPacing(HeatSettingIsOn(HeatFrameBufferSetting), HeatSettingIsOn(HeatTripleBufferSetting), HeatSettingIsOn(HeatHoldFramesSetting));
}

BOOL HeatCanMatchRefresh(void) { return UIScreen.mainScreen.maximumFramesPerSecond >= 120; }
BOOL HeatMatchesRefresh(void) { return HeatSettingIsOn(HeatMatchRefreshSetting) && HeatCanMatchRefresh(); }

NSArray<NSString *> *HeatOverlayMetrics(void) {
    return @[@"Internal Resolution", @"MetalFX Upscaling", @"RAM Usage", @"Temperature", @"GPU Time", @"CPU Usage",
             @"FPS Counter", @"Frame Time", @"Frame Time Graph"];
}

BOOL HeatOverlayShows(NSString *metric) {
    NSString *mode = HeatSetting(HeatOverlaySetting);
    if ([mode isEqualToString:@"custom"])
        return ![[HeatSetting(HeatHiddenMetricsSetting) componentsSeparatedByString:@","] containsObject:metric];
    if ([mode isEqualToString:@"minimal"]) return [@[@"Temperature", @"FPS Counter", @"Frame Time"] containsObject:metric];
    return [mode isEqualToString:@"detailed"];
}
