// The phone's sound output, a RemoteIO unit.
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>

#include "../core/log.h"
#include "ports.h"
#include "ring.h"

namespace {

AudioUnit unit;
id<NSObject> interruptions;

OSStatus Render(void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames, AudioBufferList *buffers) {
    audio::Mix(static_cast<float (*)[2]>(buffers->mBuffers[0].mData), frames);
    return noErr;
}

OSStatus StartUnit() {
    AVAudioSession *session = AVAudioSession.sharedInstance;
    // Small portions: a big one empties most of what is waiting at once.
    [session setPreferredSampleRate:audio::kRate error:nil];
    [session setPreferredIOBufferDuration:512.0 / audio::kRate error:nil];
    [session setActive:YES error:nil];
    return AudioOutputUnitStart(unit);
}

} // namespace

void audio::StartDevice() {
    const AudioComponentDescription wanted = {kAudioUnitType_Output, kAudioUnitSubType_RemoteIO, kAudioUnitManufacturer_Apple, 0, 0};
    const AudioStreamBasicDescription format = {
        .mSampleRate = kRate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32, .mReserved = 0};
    const AURenderCallbackStruct callback = {Render, nullptr};
    const UInt32 most = 4096; // what iOS asks for with the screen locked
    OSStatus error = AudioComponentInstanceNew(AudioComponentFindNext(nullptr, &wanted), &unit);
    if (!error) error = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof format);
    if (!error) error = AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &most, sizeof most);
    if (!error) error = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof callback);
    if (!error) error = AudioUnitInitialize(unit);
    if (!error) error = StartUnit();
    AVAudioSession *session = AVAudioSession.sharedInstance;
    HeatLog("audio", "output %s (%d), %.0f Hz, %.1f ms at a time", error ? "failed" : "started", int(error), session.sampleRate, session.IOBufferDuration * 1000);
    // A phone call or Siri stops the unit; without this the game would stay silent afterwards.
    interruptions = [NSNotificationCenter.defaultCenter addObserverForName:AVAudioSessionInterruptionNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        const bool ended = [note.userInfo[AVAudioSessionInterruptionTypeKey] intValue] == AVAudioSessionInterruptionTypeEnded;
        const OSStatus result = ended ? StartUnit() : noErr;
        HeatLog("audio", "interruption %s (%d)", ended ? "ended" : "began", int(result));
    }];
}

void audio::StopDevice() {
    [NSNotificationCenter.defaultCenter removeObserver:interruptions];
    interruptions = nil;
    AudioOutputUnitStop(unit); // returns when Render is not running
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    unit = nullptr;
    [AVAudioSession.sharedInstance setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:nil];
    HeatLog("audio", "output stopped");
}

// The scheduling iOS has for audio threads: a share of every grain's time, before all ordinary threads.
void audio::BecomeAudioThread(uint32_t frames) {
    thread_local bool done = false;
    if (done) return;
    done = true;
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const double grain = 1e9 * base.denom / base.numer * frames / kRate;
    thread_time_constraint_policy_data_t policy = {
        .period = uint32_t(grain), .computation = uint32_t(grain * 0.6), .constraint = uint32_t(grain), .preemptible = TRUE};
    const kern_return_t result = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                                                   reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    char name[64] = "";
    pthread_getname_np(pthread_self(), name, sizeof name);
    HeatLogDebug("audio", "thread \"%s\" now runs as an audio thread (%d)", name, result);
}
