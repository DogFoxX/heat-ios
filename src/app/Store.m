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
NSString *const HeatTextureQualitySetting = @"textureQuality";
NSString *const HeatAntiAliasingSetting = @"antiAliasing";
NSString *const HeatAnisotropySetting = @"anisotropicFiltering";
NSString *const HeatGeometrySetting = @"geometryDetail";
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
                HeatTextureQualitySetting: @[@"normal", @"medium"],
                HeatAntiAliasingSetting: @[@"off", @"fxaa", @"taa", @"smaa"],
                HeatAnisotropySetting: @[@"off", @"game", @"2", @"4", @"8", @"16"],
                HeatReflectionsSetting: @[@"normal", @"medium", @"low"],
                HeatGeometrySetting: @[@"normal", @"medium", @"low"],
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
                     HeatTextureQualitySetting: HeatMemoryFits(HeatMemoryLimit(), all) ? @"normal" : @"medium",
                     HeatAntiAliasingSetting: @"taa",
                     HeatAnisotropySetting: @"game",
                     HeatReflectionsSetting: @"normal",
                     HeatGeometrySetting: @"normal",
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
    NSString *chosen = HeatSetting(HeatTextureQualitySetting);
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

NSString *HeatAntiAliasingName(NSString *mode) {
    return @{@"taa": @"TAA (Game)", @"off": @"Off", @"fxaa": @"FXAA", @"smaa": @"SMAA"}[mode] ?: mode;
}

NSString *HeatAnisotropyName(NSString *most) {
    return @{@"game": @"2x/4x (Game)", @"off": @"Off"}[most] ?: [most stringByAppendingString:@"x"];
}

NSString *HeatReflectionsName(NSString *quality) {
    return [quality isEqualToString:@"normal"] ? @"Normal (Game)" : quality.capitalizedString;
}

NSString *const HeatReflectionsHelp = @"How sharp the reflections on cars and wet roads are. Medium: half the resolution, Low: a quarter. "
                                      @"Both reduce battery usage and heat";

NSString *HeatGeometryName(NSString *quality) { return HeatReflectionsName(quality); }
NSString *const HeatGeometryHelp = @"How detailed cars, buildings and other objects are, near and far. Medium and Low reduce battery usage and heat";

NSString *HeatTextureQualityName(NSString *quality) { return HeatReflectionsName(quality); }

NSString *HeatTextureQualityHelp(void) {
    NSString *help = @"How much room the game has for textures. Medium: half as much, so some may look softer. Reduces RAM usage. "
                     @"Applies when the game starts";
    if (HeatChoiceFits(HeatTextureQualitySetting, @"normal")) return help;
    return [help stringByAppendingString:@". Normal needs more memory than iOS gives Heat at this resolution"];
}

void HeatStartTextures(void) {
    NSString *chosen = HeatSetting(HeatTextureQualitySetting), *gets = HeatTextureQuality();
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

void HeatApplyAntiAliasing(void) {
    NSString *mode = HeatSetting(HeatAntiAliasingSetting);
    HeatGameSetAntiAliasing([mode isEqualToString:@"off"] ? "None" : [mode isEqualToString:@"fxaa"] ? "FxaaHigh"
                            : [mode isEqualToString:@"smaa"] ? "Smaa1x" : "TemporalAA");
}

void HeatApplyAnisotropy(void) {
    NSString *most = HeatSetting(HeatAnisotropySetting);
    HeatGraphicsSetAnisotropy([most isEqualToString:@"off"] ? 1 : most.intValue); // "game" is no number: 0
}

void HeatApplyReflections(void) {
    NSString *quality = HeatSetting(HeatReflectionsSetting);
    HeatGameSetReflections([quality isEqualToString:@"low"] ? 64 : [quality isEqualToString:@"medium"] ? 128 : 256);
}

void HeatApplyGeometry(void) {
    NSString *quality = HeatSetting(HeatGeometrySetting);
    HeatGameSetGeometry([quality isEqualToString:@"low"] ? 0.25 : [quality isEqualToString:@"medium"] ? 0.5 : 1);
}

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
