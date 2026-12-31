// PlayStation Network for a player who is signed out, and the trophies, which are only noted.
#include "system.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"

#include <cstring>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace {

std::mutex lock;

constexpr int32_t kArgument = int32_t(0x80550003), kSignedOut = int32_t(0x80550006), kNoUser = int32_t(0x80550007), kUsed = int32_t(0x80550008),
                  kNotUsed = int32_t(0x80550009), kSize = int32_t(0x80550011), kAborted = int32_t(0x80550012), kNoRequest = int32_t(0x80550014),
                  kNotDone = int32_t(0x80550015), kTooMany = int32_t(0x8055001D);

// --- Requests: all end with "signed out" ---

struct Request {
    bool async = false, done = false, aborted = false;
    int32_t result = 0;
};
std::map<int32_t, Request> requests;
int32_t next_request = 0x20000000;

int32_t NewRequest(bool async) {
    std::lock_guard hold(lock);
    requests[++next_request].async = async;
    return next_request;
}

int32_t Run(int32_t id) {
    std::lock_guard hold(lock);
    const auto found = requests.find(id);
    if (found == requests.end()) return id ? kNoRequest : kArgument;
    Request &request = found->second;
    request.result = request.aborted ? kAborted : request.done ? kArgument : kSignedOut;
    request.done = true;
    return request.async ? 0 : request.result;
}

int32_t Abort(int32_t id) {
    std::lock_guard hold(lock);
    const auto found = requests.find(id);
    if (found == requests.end()) return kNoRequest;
    if (!found->second.done) found->second.aborted = true;
    return 0;
}

int32_t Poll(int32_t id, int32_t *result) {
    if (!result) return kArgument;
    std::lock_guard hold(lock);
    const auto found = requests.find(id);
    if (found == requests.end()) return kNoRequest;
    if (!found->second.async || !found->second.done) return kNotDone;
    *result = found->second.result;
    return 0; // finished
}

int32_t Delete(int32_t id) {
    std::lock_guard hold(lock);
    return requests.erase(id) ? 0 : kNoRequest;
}

// --- State ---

struct Callback {
    uint64_t function = 0, argument = 0;
} callbacks[8];
int changes = 0; // of the state, not told yet

} // namespace

void console::UserLoggedIn() {
    std::lock_guard hold(lock);
    changes++;
}

PS4(int32_t, sceNpCreateRequest) { return NewRequest(false); }
PS4(int32_t, sceNpCreateAsyncRequest, const uint64_t *parameters) { return !parameters ? kArgument : parameters[0] != 24 ? kSize : NewRequest(true); }
PS4(int32_t, sceNpDeleteRequest, int32_t request) { return Delete(request); }
PS4(int32_t, sceNpAbortRequest, int32_t request) { return Abort(request); }
PS4(int32_t, sceNpPollAsync, int32_t request, int32_t *result) { return Poll(request, result); }
PS4(int32_t, sceNpCheckNpAvailabilityA, int32_t request) { return Run(request); }
PS4(int32_t, sceNpCheckPlus, int32_t request) { return Run(request); }
PS4(int32_t, sceNpGetAccountLanguageA, int32_t request) { return Run(request); }
PS4(int32_t, sceNpGetParentalControlInfoA, int32_t request) { return Run(request); }
PS4(int32_t, sceNpNotifyPlusFeature) { return 0; }
PS4(int32_t, sceNpSetContentRestriction) { return 0; }
PS4(int32_t, sceNpSetNpTitleId) { return 0; }

PS4(int32_t, sceNpGetState, int32_t user, uint32_t *state) {
    if (!state || user == -1) return kArgument;
    *state = 1; // signed out
    return 0;
}
PS4(int32_t, sceNpGetNpId, int32_t user) { return user == -1 ? kArgument : kSignedOut; }
PS4(int32_t, sceNpGetOnlineId, int32_t user) { return user == -1 ? kArgument : kSignedOut; }
PS4(int32_t, sceNpGetAccountIdA, int32_t user, uint64_t *id) {
    if (!id || user == -1) return kArgument;
    *id = 0;
    return kSignedOut;
}
PS4(int32_t, sceNpGetAccountCountryA, int32_t user, const void *country) { return !country || user == -1 ? kArgument : user != console::setup.user ? kNoUser : kSignedOut; }
PS4(int32_t, sceNpGetUserIdByAccountId) { return kSignedOut; }

PS4(int32_t, sceNpRegisterStateCallbackA, uint64_t function, uint64_t argument) {
    if (!function) return kArgument;
    std::lock_guard hold(lock);
    for (const Callback &callback : callbacks) {
        if (callback.function == function) return kUsed;
    }
    for (int32_t i = 0; i < 8; i++) {
        if (callbacks[i].function) continue;
        callbacks[i] = {function, argument};
        return i + 1;
    }
    return kTooMany;
}
PS4(int32_t, sceNpUnregisterStateCallbackA, int32_t id) {
    if (id < 1 || id > 8) return kArgument;
    std::lock_guard hold(lock);
    if (!callbacks[id - 1].function) return kNotUsed;
    callbacks[id - 1] = {};
    return 0;
}
PS4(int32_t, sceNpCheckCallback) {
    std::vector<Callback> now;
    {
        std::lock_guard hold(lock);
        if (!changes) return 0;
        changes = 0;
        for (const Callback &callback : callbacks) {
            if (callback.function) now.push_back(callback);
        }
    }
    for (const Callback &callback : now) guest::Call(callback.function, {uint64_t(console::setup.user), 1, callback.argument});
    return 0;
}

// --- Authorization ------------------------------------------------------------------------------

PS4(int32_t, sceNpAuthCreateAsyncRequest, const void *parameters) { return parameters ? NewRequest(true) : int32_t(0x80550301); }
PS4(int32_t, sceNpAuthDeleteRequest, int32_t request) { return Delete(request); }
PS4(int32_t, sceNpAuthAbortRequest, int32_t request) { return Abort(request); }
PS4(int32_t, sceNpAuthGetAuthorizationCodeA, int32_t request) { return Run(request); }
PS4(int32_t, sceNpAuthPollAsync, int32_t request, int32_t *result) { return Poll(request, result); }

// --- Web API ------------------------------------------------------------------------------------

namespace {
int32_t next_web = 0;
int32_t NewWeb() {
    std::lock_guard hold(lock);
    return ++next_web;
}
constexpr int32_t kWebSignedOut = int32_t(0x80552907);
} // namespace

PS4(int32_t, sceNpWebApiInitialize) { return NewWeb(); }
PS4(int32_t, sceNpWebApiTerminate) { return 0; }
PS4(int32_t, sceNpWebApiCreateContextA) { return NewWeb(); }
PS4(int32_t, sceNpWebApiDeleteContext) { return 0; }
PS4(int32_t, sceNpWebApiCreateHandle) { return NewWeb(); }
PS4(int32_t, sceNpWebApiDeleteHandle) { return 0; }
PS4(int32_t, sceNpWebApiCreateExtdPushEventFilter) { return NewWeb(); }
PS4(int32_t, sceNpWebApiDeleteExtdPushEventFilter) { return 0; }
PS4(int32_t, sceNpWebApiRegisterExtdPushEventCallback) { return NewWeb(); }
PS4(int32_t, sceNpWebApiUnregisterExtdPushEventCallback) { return 0; }
PS4(int32_t, sceNpWebApiCreateRequest, int32_t, uint64_t, uint64_t, uint64_t, uint64_t, int64_t *request) {
    if (!request) return int32_t(0x80552902);
    *request = NewWeb();
    return 0;
}
PS4(int32_t, sceNpWebApiDeleteRequest) { return 0; }
PS4(int32_t, sceNpWebApiAddHttpRequestHeader) { return 0; }
PS4(int32_t, sceNpWebApiAbortRequest) { return 0; }
PS4(int32_t, sceNpWebApiSendRequest2) { return kWebSignedOut; }
PS4(int32_t, sceNpWebApiReadData) { return 0; }

// --- Party, EA Access ---------------------------------------------------------------------------

namespace {
constexpr int32_t kNoParty = int32_t(0x80552506);
}
PS4(int32_t, sceNpPartyInitialize) { return 0; }
PS4(int32_t, sceNpPartyTerminate) { return 0; }
PS4(int32_t, sceNpPartyCheckCallback) { return 0; }
PS4(int32_t, sceNpPartyRegisterHandlerA) { return 0; }
PS4(int32_t, sceNpPartyShowInvitationListA) { return 0; }
PS4(int32_t, sceNpPartyLeave) { return 0; }
PS4(int32_t, sceNpPartyCreateA) { return kSignedOut; }
PS4(int32_t, sceNpPartyGetId) { return kNoParty; }
PS4(int32_t, sceNpPartyGetMembersA) { return kNoParty; }
PS4(int32_t, sceNpPartyGetMemberInfoA) { return kNoParty; }

PS4(int32_t, sceNpEAAccessInitialize) { return 0; }
PS4(int32_t, sceNpEAAccessTerminate) { return 0; }
PS4(int32_t, sceNpHasEAAccessSubscription, int32_t, bool *result) {
    if (!result) return kArgument;
    *result = false;
    return 0;
}

// --- Trophies -----------------------------------------------------------------------------------

namespace {
constexpr int32_t kTrophyArgument = int32_t(0x80551604), kTrophyDone = int32_t(0x8055160C);
int32_t next_trophy = 0;
uint32_t trophies[4]; // unlocked since the start

const core::Reset reset([] {
    requests.clear();
    next_request = 0x20000000, next_web = next_trophy = 0;
    for (Callback &callback : callbacks) callback = {};
    changes = 0;
    memset(trophies, 0, sizeof trophies);
});
} // namespace

PS4(int32_t, sceNpTrophyCreateContext, int32_t *context) { return context ? (*context = ++next_trophy, 0) : kTrophyArgument; }
PS4(int32_t, sceNpTrophyDestroyContext) { return 0; }
PS4(int32_t, sceNpTrophyCreateHandle, int32_t *handle) { return handle ? (*handle = ++next_trophy, 0) : kTrophyArgument; }
PS4(int32_t, sceNpTrophyDestroyHandle) { return 0; }
PS4(int32_t, sceNpTrophyRegisterContext) { return 0; }
PS4(int32_t, sceNpTrophyGetTrophyUnlockState, int32_t, int32_t, uint32_t *flags, uint32_t *count) {
    if (!flags || !count) return kTrophyArgument;
    std::lock_guard hold(lock);
    memcpy(flags, trophies, sizeof(trophies));
    *count = 0; // how many the game has; it is not read from the package
    return 0;
}
PS4(int32_t, sceNpTrophyUnlockTrophy, int32_t, int32_t, int32_t trophy, int32_t *platinum) {
    if (trophy < 0 || trophy > 127) return int32_t(0x8055160A);
    if (platinum) *platinum = -1;
    std::lock_guard hold(lock);
    if (trophies[trophy / 32] >> (trophy % 32) & 1) return kTrophyDone;
    trophies[trophy / 32] |= 1u << (trophy % 32);
    HeatLog("game", "trophy %d", trophy);
    return 0;
}
