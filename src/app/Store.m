#import "Store.h"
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

static NSArray<NSString *> *Steps(int from, int to) {
    NSMutableArray<NSString *> *values = [NSMutableArray array];
    for (int value = from; value <= to; value += 5) [values addObject:@(value).stringValue];
    return values;
}

static NSDictionary<NSString *, NSArray<NSString *> *> *All(void) {
    static NSDictionary *all;
    if (!all)
        all = @{HeatLogLevelSetting: @[@"off", @"normal", @"debug"],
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
                HeatOverlayOpacitySetting: Steps(5, 100)};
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

static BOOL Allowed(NSString *name, id value) {
    if (![value isKindOfClass:NSString.class] || !Defaults()[name]) return NO;
    NSArray<NSString *> *values = HeatSettingValues(name);
    return !values || [values containsObject:value];
}

static NSString *File(void) {
    return [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject
        stringByAppendingPathComponent:@"settings.json"];
}

static void Write(NSDictionary<NSString *, NSString *> *settings) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:settings options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                     error:nil];
    NSError *error = nil;
    if (![data writeToFile:File() options:NSDataWritingAtomic error:&error])
        HeatLog("settings", "not saved: %s", error.localizedDescription.UTF8String);
}

// All of them; main thread.
static NSMutableDictionary<NSString *, NSString *> *Settings(void) {
    static NSMutableDictionary<NSString *, NSString *> *settings;
    if (settings) return settings;
    settings = [Defaults() mutableCopy];
    NSData *data = [NSData dataWithContentsOfFile:File()];
    id saved = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if ([saved isKindOfClass:NSDictionary.class]) {
        for (NSString *name in Defaults())
            if (Allowed(name, saved[name])) settings[name] = saved[name];
    } else {
        Write(settings);
    }
    return settings;
}

NSArray<NSString *> *HeatSettingValues(NSString *name) { return All()[name]; }

NSString *HeatSetting(NSString *name) { return Settings()[name]; }

void HeatMoveSetting(NSString *name, NSString *value) {
    if (Allowed(name, value)) Settings()[name] = value;
}

void HeatSaveSettings(void) { Write(Settings()); }

void HeatSetSetting(NSString *name, NSString *value) {
    if (!Allowed(name, value) || [value isEqualToString:HeatSetting(name)]) return;
    HeatMoveSetting(name, value);
    HeatSaveSettings();
    HeatLog("settings", "%s: %s", name.UTF8String, value.UTF8String);
}

void HeatResetSettings(void) {
    [Settings() setDictionary:Defaults()];
    HeatSaveSettings();
    HeatLog("settings", "all back to their defaults");
}

#pragma mark - What follows from them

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
