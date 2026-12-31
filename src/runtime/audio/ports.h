// The console's sound outputs, mixed for the one of the device below.
#pragma once
#include <cstdint>

namespace audio {

enum PortType : int32_t { kMain = 0, kMusic = 1, kVoice = 2, kPersonal = 3, kController = 4, kSpatial = 126, kAuxiliary = 127 };

// A handle, or an error number of libSceAudioOut. `format`: as in ring.h.
int32_t OpenPort(PortType type, uint32_t frames, uint32_t format);
// Plays a grain and returns its frames; waits until there is room for it. Null only waits.
int32_t PlayGrain(int32_t port, const void *samples);
int32_t GrainsThatFit(int32_t port); // without waiting
int32_t ClosePort(int32_t port);

// --- The device: audio/device_ios.mm, src/pc/null_audio.cpp ---

// Opened once, with the first port. Calls Mix() on a thread of its own.
void StartDevice();
void StopDevice(); // Mix() is not called any more
void Mix(float (*out)[2], uint32_t frames);
// The calling thread makes sound of that many frames at a time, and must not come late.
void BecomeAudioThread(uint32_t frames);

} // namespace audio
