// The phone's display: takes the game's finished frames, brings them to the screen's size (MetalFX if
// it is on) and shows each when its turn has come.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The app's side. HeatScreenView is what the game is shown on; one for as long as the app runs.
#ifdef __OBJC__
@class UIView;
UIView *HeatScreenView(void);
#endif

// From the display link: when the display last took a new picture, and its interval.
void HeatScreenRefreshed(double timestamp, double interval);
// `scale`: percent of 1920x1080 that MetalFX brings the world to. The menus are always drawn at 1920x1080,
// so the finished frame has that size at least; for more, MetalFX brings all of it to the screen's.
void HeatScreenSetUpscaling(bool on, double scale);

// Each frame stays for so many of the PS4's 60 refreshes a second.
void HeatScreenSetRefreshes(int refreshes);

// How frames wait for their turn, see pace.h. Any time.
void HeatScreenSetPacing(bool buffer, bool triple, bool hold_late);

typedef struct {
    uint64_t frames;       // shown so far
    uint64_t graphics_us;  // the graphics chip has worked so long
    uint32_t width, height; // of the last frame's world, as the game drew it
    bool upscaling_failed;
} HeatScreenStats;
HeatScreenStats HeatScreenNow(void);

#ifdef __cplusplus
} // extern "C"
#endif

#if defined(__cplusplus) && defined(__OBJC__)
#import <Metal/Metal.h>
#include <functional>

namespace video {

class Screen {
  public:
    static Screen &Shared();
    virtual ~Screen() = default;
    virtual id<MTLDevice> device() = 0;
    // A picture to draw the next frame into. Nil: all of them wait for the display.
    virtual id<MTLTexture> Take(uint32_t width, uint32_t height) = 0;
    // Until one can be taken, or for `seconds`.
    virtual bool WaitForOne(double seconds) = 0;
    // What the frame shows, besides menus. No size: nothing of the game's world.
    struct World {
        uint32_t width = 0, height = 0;
        bool enlarged = false, failed = false; // by MetalFX already; or it could not
    };
    // How much of the frame's size MetalFX brings the world to, 1: all of it. 0: it is off.
    virtual double enlarges_to() = 0;
    // Its picture is complete. `shown`: called on another thread at the frame's turn, or when it can't
    // be shown; in the order of the frames.
    virtual void Show(id<MTLTexture> picture, World world, std::function<void()> shown) = 0;
    virtual void AddGraphicsTime(double seconds) = 0;
    // Until all given to Show() has been shown. No more may come meanwhile.
    virtual void Finish() = 0;
};

} // namespace video
#endif
