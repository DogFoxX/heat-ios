// System service, user service and the small libraries that only have to be there.
#include "system.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>

namespace console {
Setup setup;
Dialogs dialogs;

namespace {
std::mutex lock;
std::deque<int32_t> events;
} // namespace

void PushSystemEvent(int32_t type) {
    std::lock_guard hold(lock);
    events.push_back(type);
}
} // namespace console

using namespace console;

// --- System service -----------------------------------------------------------------------------

namespace {
constexpr int32_t kSystemParameter = int32_t(0x80A10003), kSystemNoEvent = int32_t(0x80A10004);

struct SystemStatus {
    int32_t events;
    bool covered, in_background, normal_cpu, on_air, outside;
    uint8_t reserved[11];
};
} // namespace

PS4(int32_t, sceSystemServiceParamGetInt, int32_t what, int32_t *value) {
    if (!value) return kSystemParameter;
    const host::Zone zone = host::ZoneAt(int64_t(host::WallTime() / 1000000000));
    switch (what) {
    case 1: *value = setup.language; break;
    case 2: *value = 1; break; // day, month, year
    case 3: *value = 1; break; // 24 hours
    case 4: *value = zone.offset / 60; break;
    case 5: *value = zone.summer != 0; break;
    case 1000: *value = 1; break; // cross confirms
    default: *value = 0; break;   // 7: no parental lock
    }
    return 0;
}

PS4(int32_t, sceSystemServiceGetStatus, SystemStatus *status) {
    if (!status) return kSystemParameter;
    memset(status, 0, sizeof(*status));
    std::lock_guard hold(lock);
    status->events = int32_t(events.size());
    status->normal_cpu = true;
    return 0;
}

PS4(int32_t, sceSystemServiceReceiveEvent, int32_t *event) {
    if (!event) return kSystemParameter;
    std::lock_guard hold(lock);
    if (events.empty()) return kSystemNoEvent;
    memset(event, 0, 4 + 8192);
    *event = events.front();
    events.pop_front();
    return 0;
}

PS4(int32_t, sceSystemServiceGetDisplaySafeAreaInfo, float *info) {
    if (!info) return kSystemParameter;
    memset(info, 0, 4 + 128);
    *info = 1.0f;
    return 0;
}

PS4(int32_t, sceSystemServiceHideSplashScreen) { return 0; }

// --- User service -------------------------------------------------------------------------------

namespace {
constexpr int32_t kUserInvalid = int32_t(0x80960005), kUserNoEvent = int32_t(0x80960007), kUserShort = int32_t(0x8096000A);
bool login_told = false;
} // namespace

PS4(int32_t, sceUserServiceInitialize) { return 0; }
PS4(int32_t, sceUserServiceTerminate) { return 0; }

PS4(int32_t, sceUserServiceGetInitialUser, int32_t *user) {
    if (!user) return kUserInvalid;
    *user = setup.user;
    return 0;
}

PS4(int32_t, sceUserServiceGetLoginUserIdList, int32_t *users) {
    if (!users) return kUserInvalid;
    users[0] = setup.user;
    users[1] = users[2] = users[3] = -1;
    return 0;
}

PS4(int32_t, sceUserServiceGetUserName, int32_t user, char *name, uint64_t bytes) {
    if (user == -1 || !name) return kUserInvalid;
    const std::string shown = setup.user_name.substr(0, 16);
    if (bytes < shown.size() + 1) return kUserShort;
    memcpy(name, shown.c_str(), shown.size() + 1);
    return 0;
}

// The one event there is: the player logs in at the start.
PS4(int32_t, sceUserServiceGetEvent, int32_t *event) {
    if (!event) return kUserInvalid;
    {
        std::lock_guard hold(lock);
        if (login_told) return kUserNoEvent;
        login_told = true;
    }
    event[0] = 0;
    event[1] = setup.user;
    UserLoggedIn();
    return 0;
}

// --- Things that a phone does not have, or that the app does itself -----------------------------

PS4(int32_t, sceCoredumpRegisterCoredumpHandler) { return 0; }
PS4(int32_t, sceCoredumpUnregisterCoredumpHandler) { return 0; }
PS4(int32_t, sceCoredumpWriteUserData) { return int32_t(0x81180003); } // not in the handler
PS4(int32_t, sceRazorIsLoaded) { return 0; }
PS4(int32_t, sceRazorCpuPushMarker) { return 0; }
PS4(int32_t, sceRazorCpuPushMarkerStatic) { return 0; }
PS4(int32_t, sceRazorCpuPopMarker) { return 0; }
PS4(int32_t, sceRazorCpuTagBuffer) { return 0; }
PS4(int32_t, sceRazorCpuUnTagBuffer) { return 0; }
PS4(int32_t, sceRazorCpuWriteBookmark) { return 0; }
PS4(int32_t, sceScreenShotEnable) { return 0; }
PS4(int32_t, sceScreenShotDisable) { return 0; }
PS4(int32_t, sceSharePlayInitialize) { return 0; }
PS4(int32_t, sceSharePlayTerminate) { return 0; }
PS4(int32_t, sceSharePlaySetProhibition) { return 0; }
PS4(int32_t, sceGameLiveStreamingInitialize) { return 0; }
PS4(int32_t, sceGameLiveStreamingTerminate) { return 0; }
PS4(int32_t, sceGameLiveStreamingEnableLiveStreaming) { return 0; }
PS4(int32_t, sceVideoRecordingSetInfo, uint32_t, const void *info) { return info ? 0 : int32_t(0x80A80003); }
PS4(int32_t, sceCompanionUtilGetEvent) { return int32_t(0x80AD0008); }  // none
PS4(int32_t, sceCompanionHttpdGetEvent) { return int32_t(0x80E40006); } // not started

// Everything is on the disk, nothing on a disc.
PS4(int32_t, sceDiscMapIsRequestOnHDD) { return int32_t(0x81100004); }
PS4(int32_t, Func_7C980FFB0AA27E7A, uint64_t, uint64_t, uint64_t, int32_t *a, int32_t *b, int32_t *c) {
    for (int32_t *out : {a, b, c}) {
        if (out) *out = 0;
    }
    return 0;
}

// A keyboard can be opened, but none is there.
namespace {
bool keyboard = false;
const core::Reset reset([] {
    setup = {};
    events.clear();
    login_told = keyboard = false;
});
constexpr int32_t kKeyboardClosed = int32_t(0x80BC0002);
}
PS4(int32_t, sceImeKeyboardOpen, int32_t, const void *parameters) {
    if (!parameters) return int32_t(0x80BC0031);
    if (keyboard) return int32_t(0x80BC0001);
    keyboard = true;
    return 0;
}
PS4(int32_t, sceImeKeyboardClose) {
    if (!keyboard) return kKeyboardClosed;
    keyboard = false;
    return 0;
}
PS4(int32_t, sceImeUpdate) { return keyboard ? 0 : kKeyboardClosed; }

// Functions of modules that are not there; the translation found no name for them.
PS4(int32_t, unresolved_stub, uint64_t first, uint64_t second) {
    static std::atomic<uint32_t> said{0};
    if (said++ < 8) HeatLog("system", "a function without a name was called: (%#llx, %#llx)", (unsigned long long)first, (unsigned long long)second);
    return 0;
}
