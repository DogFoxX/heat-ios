// The network, without a cable in: sockets can be made, but nothing goes out and nothing comes in.
#include "../core/call.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../kernel/errors.h"
#include "../kernel/thread.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace {

std::mutex lock;

enum NetError : int32_t { kNetBadFile = 9, kNetInvalid = 22, kNetWouldBlock = 35, kNetUnreachable = 51, kNetNotConnected = 57 };

int32_t Fail(int32_t error) {
    *guest::At<int32_t>(guest::Context()->fs_base + kernel::kNetErrno) = error;
    return int32_t(0x80410100u | uint32_t(error));
}

struct Socket {
    bool blocks = true;
    uint64_t timeout = 0; // microseconds
    uint8_t address[16] = {16, 2};
};
std::map<int32_t, Socket> sockets;
std::map<int32_t, bool> polls; // true: aborted
int32_t next = 0x4000;

// 0 or an error number.
int32_t Find(int32_t number, Socket *out = nullptr) {
    std::lock_guard hold(lock);
    const auto found = sockets.find(number);
    if (found == sockets.end()) return kNetBadFile;
    if (out) *out = found->second;
    return 0;
}

int32_t Open() {
    std::lock_guard hold(lock);
    sockets[++next];
    return next;
}

// Nothing ever comes: the error a receiver gets after its time.
int32_t Receive(int32_t number, int32_t flags) {
    Socket socket;
    if (const int32_t error = Find(number, &socket)) return error;
    if (!socket.blocks || (flags & 0x80)) return kNetWouldBlock;
    kernel::Waiting waiting("network");
    const uint64_t until = socket.timeout ? host::Now() + socket.timeout * 1000 : host::kForever;
    while (host::Now() < until && !Find(number)) host::Sleep(20000000);
    return Find(number) ? int32_t(kNetBadFile) : int32_t(kNetWouldBlock);
}

int32_t SetOption(int32_t number, int32_t level, int32_t option, const void *value, uint32_t bytes) {
    std::lock_guard hold(lock);
    const auto found = sockets.find(number);
    if (found == sockets.end()) return kNetBadFile;
    if (level == 0xFFFF && value && bytes >= 4) {
        const uint32_t number_value = *static_cast<const uint32_t *>(value);
        if (option == 0x1200) found->second.blocks = !number_value;
        if (option == 0x1006) found->second.timeout = number_value;
    }
    return 0;
}

int32_t Bind(int32_t number, const uint8_t *address, uint32_t bytes) {
    std::lock_guard hold(lock);
    const auto found = sockets.find(number);
    if (found == sockets.end()) return kNetBadFile;
    if (!address || bytes < 8) return kNetInvalid;
    memcpy(found->second.address, address, std::min<size_t>(bytes, 16));
    return 0;
}

int32_t Net(int32_t error) { return error ? Fail(error) : 0; }

} // namespace

PS4(int32_t, sceNetInit) { return 0; }
PS4(int32_t, sceNetTerm) { return 0; }
PS4(uint64_t, sceNetErrnoLoc) { return guest::Context()->fs_base + kernel::kNetErrno; }
PS4(int32_t, sceNetPoolCreate) {
    std::lock_guard hold(lock);
    return ++next;
}
PS4(int32_t, sceNetPoolDestroy) { return 0; }

PS4(int32_t, sceNetSocket) { return Open(); }
PS4(int32_t, sceNetSocketClose, int32_t socket) {
    std::lock_guard hold(lock);
    return sockets.erase(socket) ? 0 : Fail(kNetBadFile);
}
PS4(int32_t, sceNetShutdown, int32_t socket) { return Net(Find(socket)); }
PS4(int32_t, sceNetBind, int32_t socket, const uint8_t *address, uint32_t bytes) { return Net(Bind(socket, address, bytes)); }
PS4(int32_t, sceNetListen, int32_t socket) { return Net(Find(socket)); }
PS4(int32_t, sceNetConnect, int32_t socket) {
    const int32_t error = Find(socket);
    return Fail(error ? error : int32_t(kNetUnreachable));
}
PS4(int32_t, sceNetAccept, int32_t socket) { return Fail(Receive(socket, 0)); }
PS4(int32_t, sceNetRecv, int32_t socket, const void *, uint64_t, int32_t flags) { return Fail(Receive(socket, flags)); }
PS4(int32_t, sceNetRecvfrom, int32_t socket, const void *, uint64_t, int32_t flags) { return Fail(Receive(socket, flags)); }
PS4(int32_t, sceNetSend, int32_t socket) {
    const int32_t error = Find(socket);
    return Fail(error ? error : int32_t(kNetNotConnected));
}
PS4(int32_t, sceNetSendto, int32_t socket) {
    const int32_t error = Find(socket);
    return Fail(error ? error : int32_t(kNetUnreachable));
}
PS4(int32_t, sceNetSetsockopt, int32_t socket, int32_t level, int32_t option, const void *value, uint32_t bytes) {
    return Net(SetOption(socket, level, option, value, bytes));
}
PS4(int32_t, sceNetGetsockopt, int32_t socket, int32_t, int32_t, void *value, const uint32_t *bytes) {
    if (const int32_t error = Find(socket)) return Fail(error);
    if (!value || !bytes) return Fail(kNetInvalid);
    memset(value, 0, *bytes);
    return 0;
}
PS4(int32_t, sceNetGetsockname, int32_t number, uint8_t *address, uint32_t *bytes) {
    Socket socket;
    if (const int32_t error = Find(number, &socket)) return Fail(error);
    if (!address || !bytes) return Fail(kNetInvalid);
    memcpy(address, socket.address, std::min(*bytes, 16u));
    *bytes = 16;
    return 0;
}
PS4(int32_t, sceNetGetpeername, int32_t socket) {
    const int32_t error = Find(socket);
    return Fail(error ? error : int32_t(kNetNotConnected));
}

// The same for the game's POSIX calls.
PS4(int32_t, socket) { return Open(); }
PS4(int32_t, bind, int32_t socket, const uint8_t *address, uint32_t bytes) { return kernel::Posix(Bind(socket, address, bytes)); }
PS4(int64_t, recvfrom, int32_t socket, const void *, uint64_t, int32_t flags) { return kernel::Posix(Receive(socket, flags)); }
PS4(int64_t, sendto, int32_t socket) {
    const int32_t error = Find(socket);
    return kernel::Posix(error ? error : int32_t(kNetUnreachable));
}
PS4(int32_t, setsockopt, int32_t socket, int32_t level, int32_t option, const void *value, uint32_t bytes) {
    return kernel::Posix(SetOption(socket, level, option, value, bytes));
}

PS4(int32_t, sceNetEpollCreate) {
    std::lock_guard hold(lock);
    polls[++next] = false;
    return next;
}
PS4(int32_t, sceNetEpollDestroy, int32_t poll) {
    std::lock_guard hold(lock);
    return polls.erase(poll) ? 0 : Fail(kNetBadFile);
}
PS4(int32_t, sceNetEpollControl) { return 0; }
PS4(int32_t, sceNetEpollWait, int32_t poll, const void *, int32_t, int32_t microseconds) {
    kernel::Waiting waiting("network");
    const uint64_t until = microseconds < 0 ? host::kForever : host::Now() + uint64_t(microseconds) * 1000;
    for (;;) {
        {
            std::lock_guard hold(lock);
            if (!polls.contains(poll)) return Fail(kNetBadFile);
        }
        const uint64_t now = host::Now();
        if (now >= until) return 0;
        host::Sleep(std::min<uint64_t>(until - now, 20000000));
    }
}

PS4(int32_t, sceNetResolverCreate) {
    std::lock_guard hold(lock);
    return ++next;
}
PS4(int32_t, sceNetResolverDestroy) { return 0; }
PS4(int32_t, sceNetResolverAbort) { return 0; }
PS4(int32_t, sceNetResolverStartNtoa) { return Fail(225); } // no name server
PS4(int32_t, sceNetResolverGetError, int32_t, int32_t *result) {
    if (!result) return Fail(kNetInvalid);
    *result = int32_t(0x80410100u | 225);
    return 0;
}

PS4(int32_t, sceNetInetPton, int32_t family, const char *text, uint8_t *address) {
    unsigned part[4];
    char rest;
    if (family != 2 || !text || !address) return Fail(kNetInvalid);
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &part[0], &part[1], &part[2], &part[3], &rest) != 4) return 0;
    for (unsigned value : part) {
        if (value > 255) return 0;
    }
    for (int i = 0; i < 4; i++) address[i] = uint8_t(part[i]);
    return 1;
}
PS4(int32_t, sceNetGetMacAddress, uint8_t *address) {
    if (!address) return Fail(kNetInvalid);
    constexpr uint8_t kMade[6] = {2, 0, 0, 0, 0, 1}; // not a real device's
    memcpy(address, kMade, 6);
    return 0;
}

// --- State of the connection --------------------------------------------------------------------

namespace {
struct Callback {
    uint64_t function = 0, argument = 0;
    bool told = false;
} callbacks[8];
constexpr int32_t kNoAddress = int32_t(0x80412107), kOffline = int32_t(0x80412108);
} // namespace

PS4(int32_t, sceNetCtlGetState, int32_t *state) {
    if (!state) return kNoAddress;
    *state = 0;
    return 0;
}
PS4(int32_t, sceNetCtlGetResult, int32_t, int32_t *error) {
    if (!error) return kNoAddress;
    *error = 0;
    return 0;
}
PS4(int32_t, sceNetCtlGetInfo) { return kOffline; }
PS4(int32_t, sceNetCtlRegisterCallback, uint64_t function, uint64_t argument, int32_t *id) {
    if (!function || !id) return kNoAddress;
    std::lock_guard hold(lock);
    for (int32_t i = 0; i < 8; i++) {
        if (callbacks[i].function) continue;
        callbacks[i] = {function, argument, false};
        *id = i;
        return 0;
    }
    return int32_t(0x80412103);
}
PS4(int32_t, sceNetCtlUnregisterCallback, int32_t id) {
    std::lock_guard hold(lock);
    if (id < 0 || id >= 8) return int32_t(0x80412105);
    if (!callbacks[id].function) return int32_t(0x80412104);
    callbacks[id] = {};
    return 0;
}
// Each is told once that there is no connection.
PS4(int32_t, sceNetCtlCheckCallback) {
    std::vector<Callback> now;
    {
        std::lock_guard hold(lock);
        for (Callback &callback : callbacks) {
            if (!callback.function || callback.told) continue;
            callback.told = true;
            now.push_back(callback);
        }
    }
    for (const Callback &callback : now) guest::Call(callback.function, {1, callback.argument});
    return 0;
}

// --- HTTP ---------------------------------------------------------------------------------------
// Requests can be prepared; sending finds no name server.

namespace {
int32_t http_next = 0;
const core::Reset reset([] {
    sockets.clear(), polls.clear();
    next = 0x4000, http_next = 0;
    for (Callback &callback : callbacks) callback = {};
});
constexpr int32_t kHttpInvalid = int32_t(0x804311FE), kHttpBeforeSend = int32_t(0x80431065), kHttpNoServer = int32_t(0x80436002);
int32_t HttpNew() {
    std::lock_guard hold(lock);
    return ++http_next;
}
} // namespace

PS4(int32_t, sceSslInit) { return HttpNew(); }
PS4(int32_t, sceSslTerm) { return 0; }
PS4(int32_t, sceHttpInit) { return HttpNew(); }
PS4(int32_t, sceHttpTerm) { return 0; }
PS4(int32_t, sceHttpCreateTemplate) { return HttpNew(); }
PS4(int32_t, sceHttpDeleteTemplate) { return 0; }
PS4(int32_t, sceHttpCreateConnectionWithURL, int32_t, const char *address) { return address ? HttpNew() : int32_t(0x80433060); }
PS4(int32_t, sceHttpDeleteConnection) { return 0; }
PS4(int32_t, sceHttpCreateRequestWithURL2, int32_t, const char *method) { return method ? HttpNew() : kHttpInvalid; }
PS4(int32_t, sceHttpDeleteRequest) { return 0; }
PS4(int32_t, sceHttpAddRequestHeader) { return 0; }
PS4(int32_t, sceHttpSendRequest) { return kHttpNoServer; }
PS4(int32_t, sceHttpGetStatusCode) { return kHttpBeforeSend; }
PS4(int32_t, sceHttpGetAllResponseHeaders) { return kHttpBeforeSend; }
PS4(int32_t, sceHttpGetResponseContentLength) { return kHttpBeforeSend; }
PS4(int32_t, sceHttpReadData) { return kHttpBeforeSend; }
PS4(int32_t, sceHttpGetLastErrno, int32_t, int32_t *error) {
    if (!error) return kHttpInvalid;
    *error = kHttpNoServer;
    return 0;
}
PS4(int32_t, sceHttpsGetSslError, int32_t, int32_t *error, uint32_t *detail) {
    if (error) *error = 0;
    if (detail) *detail = 0;
    return 0;
}
PS4(int32_t, sceHttpCreateEpoll, int32_t, uint64_t *poll) {
    if (!poll) return kHttpInvalid;
    *poll = uint64_t(HttpNew());
    return 0;
}
PS4(int32_t, sceHttpDestroyEpoll) { return 0; }
PS4(int32_t, sceHttpSetEpoll) { return 0; }
PS4(int32_t, sceHttpUnsetEpoll) { return 0; }
PS4(int32_t, sceHttpWaitRequest, uint64_t, const void *, int32_t, int32_t microseconds) {
    host::Sleep(uint64_t(microseconds < 0 ? 100000 : microseconds) * 1000);
    return 0;
}
PS4(int32_t, sceHttpSetChunkedTransferEnabled) { return 0; }
PS4(int32_t, sceHttpSetConnectTimeOut) { return 0; }
PS4(int32_t, sceHttpSetCookieRecvCallback) { return 0; }
PS4(int32_t, sceHttpSetInflateGZIPEnabled) { return 0; }
PS4(int32_t, sceHttpSetNonblock) { return 0; }
PS4(int32_t, sceHttpSetRecvTimeOut) { return 0; }
PS4(int32_t, sceHttpSetRedirectCallback) { return 0; }
PS4(int32_t, sceHttpSetResolveRetry) { return 0; }
PS4(int32_t, sceHttpSetResolveTimeOut) { return 0; }
PS4(int32_t, sceHttpSetSendTimeOut) { return 0; }
PS4(int32_t, sceHttpsDisableOption) { return 0; }
PS4(int32_t, sceHttpsEnableOption) { return 0; }
PS4(int32_t, sceHttpsLoadCert) { return 0; }
PS4(int32_t, sceHttpsUnloadCert) { return 0; }
PS4(int32_t, sceHttpsSetSslVersion) { return 0; }
