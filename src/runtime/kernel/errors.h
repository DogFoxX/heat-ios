// The PS4 kernel's error numbers (FreeBSD's). Functions of the sceKernel kind return them with
// 0x80020000, the POSIX ones return -1 and set errno; pthread functions return the bare number.
#pragma once
#include <cstdint>

namespace kernel {

enum Error : int32_t {
    kOk = 0, kPerm = 1, kNoEntry = 2, kNoProcess = 3, kInterrupted = 4, kIo = 5, kBadFile = 9, kDeadlock = 11, kNoMemory = 12,
    kAccess = 13, kFault = 14, kBusy = 16, kExists = 17, kNoDevice = 19, kNotDirectory = 20, kIsDirectory = 21, kInvalid = 22,
    kTooManyFiles = 24, kNoSpace = 28, kSeek = 29, kReadOnly = 30, kRange = 34, kAgain = 35, kNotSupported = 45, kTimedOut = 60,
    kNameTooLong = 63, kNotEmpty = 66, kNoSystemCall = 78, kCanceled = 85,
};

inline int32_t Sce(int32_t error) { return error ? int32_t(0x80020000u | uint32_t(error)) : 0; }

// Of the calling thread, in the game's memory.
void SetErrno(int32_t error);
int32_t *ErrnoPlace();

// 0 or -1 with errno.
inline int32_t Posix(int32_t error) { return error ? (SetErrno(error), -1) : 0; }

} // namespace kernel
