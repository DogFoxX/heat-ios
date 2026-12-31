// libSceAjm, the console's sound decoder: Heat has its MP3 sounds decoded by it. A batch is a list of
// jobs in the game's memory, written by the functions below; a thread of ours does them in order.
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../host/stop.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include <minimp3.h>
#pragma clang diagnostic pop

namespace {

enum DecoderError : int32_t {
    kNoContext = int32_t(0x80930002), kNoInstance = int32_t(0x80930003), kNoBatch = int32_t(0x80930004), kArgument = int32_t(0x80930005),
    kFull = int32_t(0x80930007), kCodec = int32_t(0x80930008), kTwice = int32_t(0x80930009), kNotRegistered = int32_t(0x8093000A),
    kBusy = int32_t(0x8093000D), kNotReady = int32_t(0x8093000F), kMalformed = int32_t(0x80930011),
};
enum JobResult : int32_t { kNoInstanceResult = int32_t(0x80000004), kNoRoom = 0x10 };
enum Codec : uint32_t { kMp3 = 0, kAac = 2, kCodecs = 23 };

// The parts of a job. The low 6 bits of the first word say which, the next 20 are its value.
enum Part : uint32_t { kJob = 0, kInput = 1, kSetup = 2, kSetupFlags = 3, kRunFlags = 4, kReturnAddress = 6, kInline = 7, kOutput = 17, kReport = 18 };
struct Head {
    uint32_t kind, bytes;
    Part part() const { return Part(kind & 63); }
    uint32_t value() const { return kind >> 6 & 0xFFFFF; }
};
struct Place : Head {
    uint64_t address;
};
constexpr uint32_t HeadOf(Part part, uint32_t value = 0) { return part | (value & 0xFFFFF) << 6; }

struct Flags {
    uint64_t bits;
    bool many_frames() const { return bits >> 12 & 1; }
    bool wants_codec_info() const { return bits >> 11 & 1; }
    bool reset() const { return bits >> 13 & 1; }
    bool initialize() const { return bits >> 14 & 1; }
    bool wants_gapless() const { return bits >> 45 & 1; }
    bool wants_format() const { return bits >> 46 & 1; }
    bool wants_stream() const { return bits >> 47 & 1; }
};

struct Sound {
    std::mutex lock;
    uint32_t context;
    uint32_t bytes_per_sample; // 2: 16-bit, 4: float or 32-bit
    bool is_float;
    mp3dec_t decoder;
    mp3dec_frame_info_t last = {};
    uint64_t samples = 0;
};

struct Job {
    uint32_t instance = 0;
    Flags flags = {};
    const uint8_t *input = nullptr;
    uint32_t input_bytes = 0;
    uint8_t *output = nullptr;
    uint32_t output_bytes = 0;
    uint8_t *report = nullptr;
    uint32_t report_bytes = 0;
};
struct Batch {
    uint32_t id;
    std::vector<Job> jobs;
    bool done = false, waited = false;
};
struct Context {
    bool registered[kCodecs] = {};
    std::deque<std::shared_ptr<Batch>> queue;
    bool end = false, ended = false;
};

std::mutex lock; // for all below
std::condition_variable changed;
std::shared_ptr<Context> contexts[8];
std::vector<std::shared_ptr<Sound>> sounds(1); // by number; 0 is none
std::vector<std::shared_ptr<Batch>> batches;
uint32_t last_batch = 0;

std::shared_ptr<Context> ContextOf(uint32_t id) { return id < std::size(contexts) ? contexts[id] : nullptr; }
std::shared_ptr<Sound> SoundOf(uint32_t id) {
    const uint32_t number = id & 0x3FFF; // the codec is above
    return number < sounds.size() ? sounds[number] : nullptr;
}

struct Report {
    int32_t result, detail;
};
struct StreamReport {
    int32_t taken, given;
    uint64_t samples;
};
struct FormatReport {
    uint32_t channels, mask, rate, format, bits_per_second, unused;
};

// Decodes the frame at the input, or all of them.
int32_t Decode(Sound &sound, const Job &job, StreamReport &stream, uint32_t &frames) {
    uint32_t taken = 0, given = 0;
    int32_t result = 0;
    while (taken < job.input_bytes && given < job.output_bytes) {
        int16_t samples[MINIMP3_MAX_SAMPLES_PER_FRAME];
        const int count = mp3dec_decode_frame(&sound.decoder, job.input + taken, int(job.input_bytes - taken), samples, &sound.last);
        if (sound.last.frame_bytes <= 0) break; // not a whole frame
        taken = std::min(taken + uint32_t(sound.last.frame_bytes), job.input_bytes);
        if (count <= 0) continue; // no sound in it
        const uint32_t channels = uint32_t(sound.last.channels), all = uint32_t(count) * channels;
        const uint32_t fit = std::min(all, (job.output_bytes - given) / sound.bytes_per_sample);
        uint8_t *to = job.output + given;
        if (sound.bytes_per_sample == 2) memcpy(to, samples, fit * 2);
        else if (sound.is_float)
            for (uint32_t i = 0; i < fit; i++) reinterpret_cast<float *>(to)[i] = float(samples[i]) / 32768;
        else
            for (uint32_t i = 0; i < fit; i++) reinterpret_cast<int32_t *>(to)[i] = int32_t(samples[i]) * 65536;
        given += fit * sound.bytes_per_sample;
        sound.samples += fit / channels;
        frames++;
        if (fit < all) result = kNoRoom;
        if (result || !job.flags.many_frames()) break;
    }
    stream.taken = int32_t(taken), stream.given = int32_t(given);
    return result;
}

void Do(const Job &job) {
    // The report's parts follow each other in this order; what the job did not ask for is not there.
    uint8_t *at = job.report, *const end = at ? at + job.report_bytes : nullptr;
    const auto put = [&](const auto &part) {
        if (!at || at + sizeof part > end) return;
        memcpy(at, &part, sizeof part);
        at += sizeof part;
    };
    std::shared_ptr<Sound> sound;
    {
        std::lock_guard hold(lock);
        sound = SoundOf(job.instance);
    }
    if (!sound) return put(Report{kNoInstanceResult, 0});
    std::lock_guard hold(sound->lock);
    if (job.flags.reset() || job.flags.initialize()) mp3dec_init(&sound->decoder);
    if (job.flags.reset()) sound->samples = 0;
    Report report = {};
    StreamReport stream = {};
    uint32_t frames = 0;
    if (job.input && job.output) report.result = Decode(*sound, job, stream, frames);
    stream.samples = sound->samples;
    put(report);
    if (job.flags.wants_stream()) put(stream);
    if (job.flags.wants_format()) {
        const mp3dec_frame_info_t &last = sound->last;
        put(FormatReport{uint32_t(last.channels), last.channels == 1 ? 4u : 3u, uint32_t(last.hz), sound->bytes_per_sample == 2 ? 0u : sound->is_float ? 2u : 1u,
                         uint32_t(last.bitrate_kbps) * 1000, 0});
    }
    if (job.flags.wants_gapless()) put(uint64_t(0));
    if (job.flags.many_frames()) put(uint64_t(frames));
}

void Work(void *argument) {
    const std::unique_ptr<std::shared_ptr<Context>> kept(static_cast<std::shared_ptr<Context> *>(argument));
    Context &context = **kept;
    std::unique_lock hold(lock);
    while (true) {
        changed.wait(hold, [&] { return context.end || !context.queue.empty(); }); // not one of the game's threads
        if (context.queue.empty()) break;
        const std::shared_ptr<Batch> batch = context.queue.front();
        context.queue.pop_front();
        hold.unlock();
        for (const Job &job : batch->jobs) Do(job);
        hold.lock();
        batch->done = true;
        changed.notify_all();
    }
    context.ended = true;
    changed.notify_all();
}

bool Read(const uint8_t *at, uint32_t bytes, std::vector<Job> *jobs) {
    const uint8_t *const end = at + bytes;
    while (at + sizeof(Head) <= end) {
        const Head &head = *reinterpret_cast<const Head *>(at);
        at += sizeof(Head);
        if (head.bytes > size_t(end - at)) return false;
        const uint8_t *part = at;
        at += head.bytes;
        if (head.part() == kInline) continue;
        if (head.part() != kJob) return false;
        Job job;
        job.instance = head.value();
        while (part + sizeof(Head) <= at) {
            const Head &each = *reinterpret_cast<const Head *>(part);
            if (each.part() == kSetupFlags || each.part() == kRunFlags) {
                job.flags.bits = uint64_t(each.value()) << 32 | each.bytes;
                part += sizeof(Head);
                continue;
            }
            if (part + sizeof(Place) > at) return false;
            const Place &place = *reinterpret_cast<const Place *>(part);
            part += sizeof(Place);
            uint8_t *memory = guest::At(place.address);
            switch (place.part()) {
            case kInput: job.input = memory, job.input_bytes = place.bytes; break;
            case kOutput: job.output = memory, job.output_bytes = place.bytes; break;
            case kReport: job.report = memory, job.report_bytes = place.bytes; break;
            case kSetup: case kReturnAddress: break;
            default: return false;
            }
        }
        jobs->push_back(job);
    }
    return true;
}

// Writes a job's parts one after the other.
class Writer {
  public:
    Writer(uint8_t *at, uint32_t instance) : start_(at), at_(at + sizeof(Head)), instance_(instance) {}
    void Put(Part part, uint64_t address, uint64_t bytes) {
        const Place place = {{HeadOf(part), uint32_t(bytes)}, address};
        memcpy(at_, &place, sizeof place);
        at_ += sizeof place;
    }
    void Put(Part part, uint64_t flags) {
        const Head head = {HeadOf(part, uint32_t(flags >> 32)), uint32_t(flags)};
        memcpy(at_, &head, sizeof head);
        at_ += sizeof head;
    }
    uint8_t *End() {
        const Head head = {HeadOf(kJob, instance_), uint32_t(at_ - start_ - sizeof(Head))};
        memcpy(start_, &head, sizeof head);
        return at_;
    }

  private:
    uint8_t *start_, *at_;
    uint32_t instance_;
};

} // namespace

static const core::Reset reset([] {
    std::unique_lock hold(lock);
    for (std::shared_ptr<Context> &context : contexts) {
        if (!context) continue;
        context->queue.clear();
        context->end = true;
        changed.notify_all();
        changed.wait(hold, [&] { return context->ended; });
        context = nullptr;
    }
    sounds.assign(1, nullptr);
    batches.clear();
    last_batch = 0;
});

PS4(int32_t, sceAjmInitialize, int64_t reserved, uint32_t *id) {
    if (reserved || !id) return kArgument;
    std::lock_guard hold(lock);
    for (uint32_t i = 1; i < std::size(contexts); i++) {
        if (contexts[i]) continue;
        contexts[i] = std::make_shared<Context>();
        auto *own = new std::shared_ptr<Context>(contexts[i]);
        if (!host::StartThread("Sound decoder", 512 << 10, 400, Work, own)) {
            delete own;
            contexts[i] = nullptr;
            return kFull;
        }
        *id = i;
        return 0;
    }
    return kFull;
}
PS4(int32_t, sceAjmFinalize, uint32_t id) {
    std::unique_lock hold(lock);
    const std::shared_ptr<Context> context = ContextOf(id);
    if (!context) return kNoContext;
    context->end = true;
    changed.notify_all();
    host::WaitUntil(changed, hold, [&] { return context->ended; });
    contexts[id] = nullptr;
    return 0;
}
PS4(int32_t, sceAjmModuleRegister, uint32_t id, uint32_t codec, int64_t reserved) {
    std::lock_guard hold(lock);
    const std::shared_ptr<Context> context = ContextOf(id);
    if (!context) return kNoContext;
    if (reserved || codec >= kCodecs) return kArgument;
    return std::exchange(context->registered[codec], true) ? kTwice : 0;
}
PS4(int32_t, sceAjmModuleUnregister, uint32_t id, uint32_t codec) {
    std::lock_guard hold(lock);
    const std::shared_ptr<Context> context = ContextOf(id);
    if (!context) return kNoContext;
    if (codec >= kCodecs) return kArgument;
    context->registered[codec] = false;
    return 0;
}
PS4(int32_t, sceAjmInstanceCreate, uint32_t id, uint32_t codec, uint64_t flags, uint32_t *instance) {
    std::lock_guard hold(lock);
    const std::shared_ptr<Context> context = ContextOf(id);
    if (!context) return kNoContext;
    if (codec >= kCodecs || !instance) return kArgument;
    if (!context->registered[codec]) return kNotRegistered;
    if (codec != kMp3) {
        HeatLog("audio", "a sound of the kind %u cannot be decoded", codec);
        return kCodec;
    }
    size_t number = std::find(sounds.begin() + 1, sounds.end(), nullptr) - sounds.begin();
    if (number > 0x3FFF) return kFull;
    if (number == sounds.size()) sounds.push_back(nullptr);
    auto sound = std::make_shared<Sound>();
    const uint32_t format = flags >> 7 & 7;
    sound->context = id, sound->bytes_per_sample = format ? 4 : 2, sound->is_float = format == 2;
    mp3dec_init(&sound->decoder);
    sounds[number] = sound;
    *instance = uint32_t(number) | codec << 14;
    return 0;
}
PS4(int32_t, sceAjmInstanceDestroy, uint32_t id, uint32_t instance) {
    std::lock_guard hold(lock);
    const std::shared_ptr<Sound> sound = SoundOf(instance);
    if (!sound || sound->context != id) return kNoInstance;
    sounds[instance & 0x3FFF] = nullptr;
    return 0;
}

PS4(void *, sceAjmBatchJobControlBufferRa, uint8_t *at, uint32_t instance, uint64_t flags, uint64_t setup, uint64_t setup_bytes, uint64_t report,
    uint64_t report_bytes, uint64_t caller) {
    Writer job(at, instance);
    if (caller) job.Put(kReturnAddress, caller, 0);
    job.Put(kSetup, setup, setup_bytes);
    job.Put(kSetupFlags, flags);
    job.Put(kReport, report, report_bytes);
    return job.End();
}
PS4(void *, sceAjmBatchJobRunBufferRa, uint8_t *at, uint32_t instance, uint64_t flags, uint64_t input, uint64_t input_bytes, uint64_t output,
    uint64_t output_bytes, uint64_t report, uint64_t report_bytes, uint64_t caller) {
    Writer job(at, instance);
    if (caller) job.Put(kReturnAddress, caller, 0);
    job.Put(kInput, input, input_bytes);
    job.Put(kRunFlags, flags);
    job.Put(kOutput, output, output_bytes);
    job.Put(kReport, report, report_bytes);
    return job.End();
}
PS4(int32_t, sceAjmBatchStartBuffer, uint32_t id, const uint8_t *jobs, uint32_t bytes, int32_t, void *, uint32_t *number) {
    if (!jobs || !number || bytes & 7) return kMalformed;
    auto batch = std::make_shared<Batch>();
    if (!Read(jobs, bytes, &batch->jobs)) return kMalformed;
    std::lock_guard hold(lock);
    const std::shared_ptr<Context> context = ContextOf(id);
    if (!context) return kNoContext;
    if (!++last_batch) last_batch = 1;
    batch->id = *number = last_batch;
    batches.push_back(batch);
    // Batches that nobody waited for.
    if (batches.size() > 512) batches.erase(batches.begin());
    context->queue.push_back(batch);
    changed.notify_all();
    return 0;
}
PS4(int32_t, sceAjmBatchWait, uint32_t id, uint32_t number, uint32_t milliseconds, void *) {
    std::unique_lock hold(lock);
    if (!ContextOf(id)) return kNoContext;
    const auto found = std::find_if(batches.begin(), batches.end(), [&](const auto &each) { return each->id == number; });
    if (found == batches.end()) return kNoBatch;
    const std::shared_ptr<Batch> batch = *found;
    if (batch->waited) return kBusy; // another thread waits for it
    if (!batch->done) {
        if (!milliseconds) return kNotReady;
        batch->waited = true;
        const auto done = [&] { return batch->done; };
        if (milliseconds == UINT32_MAX) host::WaitUntil(changed, hold, done);
        else changed.wait_for(hold, std::chrono::milliseconds(milliseconds), done);
        batch->waited = false;
        if (!batch->done) return kNotReady;
    }
    std::erase(batches, batch); // its number is free now
    return 0;
}
