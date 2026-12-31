// libSceUsbd, with which the game's wheel library (logiWheel.prx) looks for wheels: none is ever
// plugged in. What needs a device can't be reached then, and says so.
#include "../core/call.h"
#include "../host/host.h"

namespace {
constexpr int32_t kNoSuchDevice = int32_t(0x80240004);
} // namespace

PS4(int32_t, sceUsbdInit) { return 0; }
PS4(void, sceUsbdExit) {}
PS4(int64_t, sceUsbdGetDeviceList, uint64_t *list) {
    if (list) *list = 0;
    return 0;
}
PS4(void, sceUsbdFreeDeviceList) {}
// Waits for transfers; the wheel thread calls it in a loop.
PS4(int32_t, sceUsbdHandleEventsTimeout, const int64_t *time) {
    const int64_t wanted = time ? time[0] * 1000000 + time[1] : 0;
    host::Sleep(uint64_t(wanted < 100000 ? 100000 : wanted > 1000000 ? 1000000 : wanted) * 1000);
    return 0;
}

#define NO_DEVICE(name)                                                                                                \
    PS4(int32_t, name) { return kNoSuchDevice; }
NO_DEVICE(sceUsbdAttachKernelDriver)
NO_DEVICE(sceUsbdCheckConnected)
NO_DEVICE(sceUsbdClaimInterface)
NO_DEVICE(sceUsbdControlTransfer)
NO_DEVICE(sceUsbdGetConfigDescriptor)
NO_DEVICE(sceUsbdGetDeviceDescriptor)
NO_DEVICE(sceUsbdInterruptTransfer)
NO_DEVICE(sceUsbdKernelDriverActive)
NO_DEVICE(sceUsbdOpen)
NO_DEVICE(sceUsbdReleaseInterface)
NO_DEVICE(sceUsbdSetConfiguration)
NO_DEVICE(sceUsbdSubmitTransfer)
#undef NO_DEVICE

#define NOTHING(name)                                                                                                  \
    PS4(uint64_t, name) { return 0; }
NOTHING(sceUsbdAllocTransfer)
NOTHING(sceUsbdClose)
NOTHING(sceUsbdControlTransferGetData)
NOTHING(sceUsbdFillControlSetup)
NOTHING(sceUsbdFillControlTransfer)
NOTHING(sceUsbdFillInterruptTransfer)
NOTHING(sceUsbdFreeConfigDescriptor)
NOTHING(sceUsbdFreeTransfer)
NOTHING(sceUsbdGetBusNumber)
NOTHING(sceUsbdGetDeviceAddress)
#undef NOTHING

// The same library asks for wheels among the controllers.
PS4(int32_t, scePadOpenExt) { return int32_t(0x80920007); } // not connected
PS4(int32_t, scePadGetExtControllerInformation) { return int32_t(0x80920003); }
PS4(int32_t, scePadGetFeatureReport) { return int32_t(0x80920003); }
PS4(int32_t, scePadOutputReport) { return int32_t(0x80920003); }
PS4(int32_t, scePadDeviceClassParseData) { return int32_t(0x80920003); }
