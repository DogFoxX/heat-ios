#include "commands.h"

#include "../core/log.h"

#include <algorithm>
#include <iterator>
#include <unistd.h>
#include <utility>

namespace gpu {

constexpr uint64_t kChunkBytes = 8 << 20, kPrivateChunkBytes = 2 << 20;
constexpr uint64_t kPage = 16 << 10, kWindow = 4 << 20; // of the game's memory, in one buffer
// Some descriptors claim gigabytes; no program reads so much.
constexpr uint64_t kMostAsked = 256 << 20;
constexpr uint64_t kIdlePairs = 200; // a frame has 5 to 15
constexpr uint32_t kSamples = 4096; // in one buffer, the most that Metal takes

// The one renderer there is, for HeatTraceGPU().
static std::mutex current_lock;
static Commands *current;

Commands::Commands(id<MTLDevice> device) : device_(device), trace_(device) {
    queue_ = [device newCommandQueueWithMaxCommandBufferCount:128];
    queue_.label = @"heat";
    event_ = [device newEvent];
    before_ = NewBuffer(@"before 1");
    Begin();
    const std::lock_guard guard(current_lock);
    current = this;
}

Commands::~Commands() {
    {
        const std::lock_guard guard(current_lock);
        if (current == this) current = nullptr;
    }
    Wait();
    while (running_) usleep(100);
}

id<MTLCommandBuffer> Commands::NewBuffer(NSString *name) {
    MTLCommandBufferDescriptor *d = [MTLCommandBufferDescriptor new];
    if (diagnose_) d.errorOptions = MTLCommandBufferErrorOptionEncoderExecutionStatus;
    id<MTLCommandBuffer> buffer = [queue_ commandBufferWithDescriptor:d];
    buffer.label = name;
    return buffer;
}

// Metal calls the handlers of a buffer that is never sent too, when it goes away: after us, if that
// is because we do. So they are only added here.
void Commands::Send(id<MTLCommandBuffer> buffer, bool last) {
    running_++;
    const uint64_t pair = pair_;
    __block After after;
    if (last) after = {std::exchange(then_, {}), std::exchange(changes_, {})};
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> finished) {
        Finished(finished, pair);
        if (last) Done(pair, std::move(after));
        running_--; // after that, this object may be gone
    }];
    [buffer commit];
}

// Metal does not promise that a buffer is done only after those before it.
void Commands::Done(uint64_t pair, After after) {
    {
        const std::lock_guard guard(lock_);
        after.failed = std::erase(failed_, pair) != 0;
    }
    {
        const std::lock_guard guard(order_);
        early_[pair] = std::move(after);
        while (!early_.empty() && early_.begin()->first == done_ + 1) {
            const After &next = early_.begin()->second;
            if (next.failed) {
                if (repair_) repair_(next.changes);
                uint64_t none = 0;
                lost_.compare_exchange_strong(none, done_ + 1);
            }
            done_++; // first: the game may answer to what the work tells it before we are back here
            worked_before_ = std::exchange(worked_until_, worked_.load());
            for (const auto &work : next.then) work();
            early_.erase(early_.begin());
        }
    }
    if (on_done_) on_done_();
}

void Commands::Encode(const Written &w) {
    [(id<MTLBlitCommandEncoder>)open_ copyFromBuffer:w.from sourceOffset:w.from_offset toBuffer:w.to destinationOffset:w.to_offset size:w.bytes];
}

void Commands::Write(uint64_t address, const GuestBuffers::Place &to, const Slice &from, uint64_t bytes) {
    const Written written = {address, bytes, to.buffer, from.buffer, to.offset, from.offset};
    if (kind_ == kBlit) return Encode(written);
    // The same place again: only the last one counts.
    std::erase_if(waiting_, [&](const Written &w) { return w.address >= address && w.address + w.bytes <= address + bytes; });
    waiting_.push_back(written);
    for (uint64_t page = address >> 12; page <= (address + bytes - 1) >> 12; page++) waiting_pages_[page >> 6 & 15] |= 1ull << (page & 63);
}

bool Commands::Waits(uint64_t address, uint64_t bytes) const {
    if (waiting_.empty() || !bytes) return false;
    const uint64_t first = address >> 12, last = (address + bytes - 1) >> 12;
    if (last - first < 8) {
        bool some = false;
        for (uint64_t page = first; page <= last; page++) some |= waiting_pages_[page >> 6 & 15] >> (page & 63) & 1;
        if (!some) return false;
    }
    return std::any_of(waiting_.begin(), waiting_.end(), [&](const Written &w) { return w.address < address + bytes && w.address + w.bytes > address; });
}

id<MTLCommandBuffer> Commands::Main() {
    Settle();
    End();
    used_ = true;
    return main_;
}

void Commands::Order() {
    [Main() encodeSignalEvent:event_ value:++events_];
    Commit();
    [before_ encodeWaitForEvent:event_ value:events_];
    before_.label = [NSString stringWithFormat:@"before %llu, after an event", pair_]; // for the log, should the chip hang
    used_before_ = true;
}

void Commands::Finished(id<MTLCommandBuffer> finished, uint64_t pair) {
    const std::lock_guard guard(lock_);
    times_.emplace_back(finished.GPUStartTime, finished.GPUEndTime);
    if (finished.GPUEndTime > busy_until_) { // the time that two of them share counts once
        worked_ = worked_ + finished.GPUEndTime - std::max(busy_until_, finished.GPUStartTime);
        busy_until_ = finished.GPUEndTime;
    }
    if (finished.status != MTLCommandBufferStatusError) return;
    failed_.push_back(pair);
    if (!use_.errors) trace_.Report("the chip lost work");
    if (++use_.errors > 8) return;
    HeatLog("render", "%s failed after %.1f ms: %s", finished.label.UTF8String,
            (finished.GPUEndTime - finished.GPUStartTime) * 1000, finished.error.localizedDescription.UTF8String);
    NSArray<id<MTLCommandBufferEncoderInfo>> *encoders = finished.error.userInfo[MTLCommandBufferEncoderInfoErrorKey];
    uint32_t complete = 0, said = 0;
    for (id<MTLCommandBufferEncoderInfo> info in encoders) complete += info.errorState == MTLCommandEncoderErrorStateCompleted;
    if (encoders.count) HeatLog("render", "  %u of its %lu parts were done", complete, (unsigned long)encoders.count);
    // Also for one that iOS calls a victim: what it was at when everything stopped.
    static const char *const kStates[] = {"state unknown", "done", "affected", "not begun", "at fault"};
    for (id<MTLCommandBufferEncoderInfo> info in encoders)
        if (info.errorState != MTLCommandEncoderErrorStateCompleted && said++ < 3)
            HeatLog("render", "  %s: %s", size_t(info.errorState) < std::size(kStates) ? kStates[info.errorState] : "?", info.label.UTF8String);
}

void Commands::Begin() {
    pair_++;
    if (used_before_) before_ = NewBuffer([NSString stringWithFormat:@"before %llu", pair_]);
    used_ = used_before_ = false;
    main_ = NewBuffer([NSString stringWithFormat:@"main %llu", pair_]);
    ended_ = 0;
}

void Commands::End() {
    if (kind_ == kNone) return;
    Ends(false);
    [open_ endEncoding];
    open_ = nil;
    kind_ = kNone;
    encoder_ = 0;
    ended_++;
}

id<MTLBlitCommandEncoder> Commands::Blit(NSString *what) {
    if (kind_ != kBlit) {
        End();
        MTLBlitPassDescriptor *pass = [MTLBlitPassDescriptor new];
        id<MTLCounterSampleBuffer> samples;
        uint32_t first;
        if (TakeSamples(2, &samples, &first)) {
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
        }
        open_ = [main_ blitCommandEncoderWithDescriptor:pass];
        used_ = true;
        Opened(open_, samples, false);
        open_.label = what;
        kind_ = kBlit;
        encoder_ = ++encoders_;
        for (const Written &w : waiting_) Encode(w);
        waiting_.clear();
        std::fill(std::begin(waiting_pages_), std::end(waiting_pages_), 0);
    } else if (timed() && ![open_.label containsString:what]) {
        open_.label = [NSString stringWithFormat:@"%@, %@", open_.label, what];
    }
    return (id<MTLBlitCommandEncoder>)open_;
}

id<MTLComputeCommandEncoder> Commands::Compute() {
    if (kind_ != kCompute) {
        End();
        MTLComputePassDescriptor *pass = [MTLComputePassDescriptor new];
        pass.dispatchType = MTLDispatchTypeConcurrent;
        id<MTLCounterSampleBuffer> samples;
        uint32_t first;
        if (TakeSamples(2, &samples, &first)) {
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
        }
        open_ = [main_ computeCommandEncoderWithDescriptor:pass];
        used_ = true;
        Opened(open_, samples, false);
        open_.label = @"dispatches";
        kind_ = kCompute;
        encoder_ = ++encoders_;
    }
    return (id<MTLComputeCommandEncoder>)open_;
}

id<MTLRenderCommandEncoder> Commands::Render(MTLRenderPassDescriptor *pass, NSString *name) {
    End();
    id<MTLCounterSampleBuffer> samples;
    uint32_t first;
    if (TakeSamples(4, &samples, &first)) {
        MTLRenderPassSampleBufferAttachmentDescriptor *a = pass.sampleBufferAttachments[0];
        a.sampleBuffer = samples;
        a.startOfVertexSampleIndex = first;
        a.endOfVertexSampleIndex = first + 1;
        a.startOfFragmentSampleIndex = first + 2;
        a.endOfFragmentSampleIndex = first + 3;
    }
    open_ = [main_ renderCommandEncoderWithDescriptor:pass];
    used_ = true;
    Opened(open_, samples, false);
    open_.label = name;
    kind_ = kRender;
    encoder_ = ++encoders_;
    const std::lock_guard guard(lock_);
    use_.passes++;
    return (id<MTLRenderCommandEncoder>)open_;
}

id<MTLBlitCommandEncoder> Commands::BlitBefore() {
    if (kind_before_ != kBlit) {
        Ends(true);
        [open_before_ endEncoding];
        MTLBlitPassDescriptor *pass = [MTLBlitPassDescriptor new];
        id<MTLCounterSampleBuffer> samples;
        uint32_t first;
        if (TakeSamples(2, &samples, &first, true)) {
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
        }
        open_before_ = [before_ blitCommandEncoderWithDescriptor:pass];
        Opened(open_before_, samples, true);
        used_before_ = true;
        open_before_.label = @"uploads";
        kind_before_ = kBlit;
        encoder_before_ = ++encoders_;
    }
    return (id<MTLBlitCommandEncoder>)open_before_;
}

id<MTLComputeCommandEncoder> Commands::ComputeBefore() {
    if (kind_before_ != kCompute) {
        Ends(true);
        [open_before_ endEncoding];
        // Neither patches nor the textures that are filled here depend on each other.
        MTLComputePassDescriptor *pass = [MTLComputePassDescriptor new];
        pass.dispatchType = MTLDispatchTypeConcurrent;
        id<MTLCounterSampleBuffer> samples;
        uint32_t first;
        if (TakeSamples(2, &samples, &first, true)) {
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
        }
        open_before_ = [before_ computeCommandEncoderWithDescriptor:pass];
        Opened(open_before_, samples, true);
        used_before_ = true;
        open_before_.label = @"patches";
        kind_before_ = kCompute;
        encoder_before_ = ++encoders_;
    }
    return (id<MTLComputeCommandEncoder>)open_before_;
}

id<MTLComputeCommandEncoder> Commands::ComputeBetween() {
    if (!open_between_) {
        between_ = NewBuffer([NSString stringWithFormat:@"between %llu", pair_]);
        MTLComputePassDescriptor *pass = [MTLComputePassDescriptor new];
        pass.dispatchType = MTLDispatchTypeConcurrent;
        id<MTLCounterSampleBuffer> samples;
        uint32_t first;
        if (TakeSamples(2, &samples, &first, true)) {
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
        }
        open_between_ = [between_ computeCommandEncoderWithDescriptor:pass];
        if (samples && !taken_) sampled_.back().encoder = open_between_;
        traced_between_ = std::exchange(taken_, nullptr);
        open_between_.label = @"patches, second program";
        encoder_between_ = ++encoders_;
    }
    return (id<MTLComputeCommandEncoder>)open_between_;
}

void Commands::EndBetween() {
    if (!open_between_) return;
    if (ChipTrace::Part *part = std::exchange(traced_between_, nullptr)) trace_.Name(part, open_between_.label);
    [open_between_ endEncoding];
    open_between_ = nil;
}

void Commands::Commit() {
    @autoreleasepool {
        Settle();
        End();
        Ends(true);
        [open_before_ endEncoding];
        open_before_ = nil;
        kind_before_ = kNone;
        EndBetween();
        if (used_before_) Send(before_, false); // else the next pair takes it
        if (between_) Send(between_, false);
        between_ = nil;
        Send(main_, true);
        last_ = main_;
        // Metal lets a pass that writes to a buffer wait for all that read it, so that pairs do not
        // share those that the graphics chip fills.
        private_.open = SIZE_MAX;
        {
            const std::lock_guard guard(lock_);
            use_.pairs++;
        }
        Begin();
    }
}

void Commands::Wait() {
    if (!empty()) Commit();
    [last_ waitUntilCompleted];
}

Commands::Use Commands::TakeUse() {
    const std::lock_guard guard(lock_);
    std::sort(times_.begin(), times_.end());
    double end = 0;
    for (const auto &[from, to] : times_) {
        if (to <= end || to <= from) continue;
        use_.seconds += to - std::max(from, end);
        end = to;
    }
    times_.clear();
    use_.encoders = uint32_t(encoders_);
    const Use use = use_;
    use_ = {};
    return use;
}

void Commands::set_timed(bool on) {
    timed_ = on && [device_ supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary];
    if (on && !timed_) HeatLog("render", "this graphics chip does not say how long an encoder took");
    if (timed_) [device_ sampleTimestamps:&processor_start_ gpuTimestamp:&graphics_start_];
}

void Commands::Opened(id<MTLCommandEncoder> encoder, id<MTLCounterSampleBuffer> samples, bool before) {
    if (samples && !taken_) sampled_.back().encoder = encoder;
    (before ? traced_before_ : traced_) = std::exchange(taken_, nullptr);
}

void Commands::Ends(bool before) {
    if (ChipTrace::Part *part = std::exchange(before ? traced_before_ : traced_, nullptr)) trace_.Name(part, before ? open_before_.label : open_.label);
}

bool Commands::TakeSamples(uint32_t count, id<MTLCounterSampleBuffer> *buffer, uint32_t *first, bool before) {
    *buffer = nil;
    if (!timed_) {
        taken_ = diagnose_ ? trace_.Begin(pair_, done_, before, count) : nullptr;
        if (!taken_) return false;
        *buffer = taken_->samples;
        *first = taken_->first;
        return true;
    }
    if (samples_.empty() || samples_.back().used + count > kSamples) {
        MTLCounterSampleBufferDescriptor *d = [MTLCounterSampleBufferDescriptor new];
        for (id<MTLCounterSet> set in device_.counterSets)
            if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) d.counterSet = set;
        d.sampleCount = kSamples;
        d.storageMode = MTLStorageModeShared;
        NSError *error = nil;
        id<MTLCounterSampleBuffer> made = d.counterSet ? [device_ newCounterSampleBufferWithDescriptor:d error:&error] : nil;
        if (!made) {
            HeatLog("render", "no times of encoders: %s", error ? error.localizedDescription.UTF8String : "no such counter");
            timed_ = false;
            return false;
        }
        samples_.push_back({made, 0});
    }
    Samples &samples = samples_.back();
    *buffer = samples.buffer;
    *first = samples.used;
    samples.used += count;
    sampled_.push_back({nil, samples_.size() - 1, *first, count});
    return true;
}

std::vector<Commands::Timed> Commands::TakeTimes() {
    std::vector<Timed> all;
    MTLTimestamp processor = 0, graphics = 0;
    [device_ sampleTimestamps:&processor gpuTimestamp:&graphics];
    // The processor's are nanoseconds, the graphics chip has a clock of its own.
    const double tick = graphics > graphics_start_ ? double(processor - processor_start_) / double(graphics - graphics_start_) / 1e9 : 0;
    std::vector<NSData *> data;
    for (const Samples &s : samples_) data.push_back([s.buffer resolveCounterRange:NSMakeRange(0, s.used)]);
    std::map<std::string, Timed> names;
    for (const Sampled &s : sampled_) {
        NSData *resolved = data[s.buffer];
        if (!s.encoder || resolved.length < (s.first + s.count) * sizeof(MTLCounterResultTimestamp)) continue;
        const auto *times = static_cast<const MTLCounterResultTimestamp *>(resolved.bytes) + s.first;
        Timed &t = names[s.encoder.label ? s.encoder.label.UTF8String : ""];
        t.count++;
        for (uint32_t i = 0; i + 1 < s.count; i += 2) {
            const uint64_t from = times[i].timestamp, to = times[i + 1].timestamp;
            if (from && from != MTLCounterErrorValue && to != MTLCounterErrorValue && to > from) t.seconds += double(to - from) * tick;
        }
    }
    for (auto &[name, t] : names) t.name = name, all.push_back(t);
    std::sort(all.begin(), all.end(), [](const Timed &a, const Timed &b) { return a.seconds > b.seconds; });
    samples_.clear();
    sampled_.clear();
    return all;
}

Slice Commands::TakeFrom(Ring &ring, uint64_t bytes, uint64_t alignment, MTLResourceOptions options) {
    bytes = std::max<uint64_t>(bytes, 16);
    uint64_t at = 0;
    if (ring.open != SIZE_MAX) at = (ring.chunks[ring.open].used + alignment - 1) / alignment * alignment;
    if (ring.open == SIZE_MAX || at + bytes > ring.chunks[ring.open].buffer.length) {
        ring.open = SIZE_MAX;
        const uint64_t done = done_;
        for (size_t i = 0; i < ring.chunks.size() && ring.open == SIZE_MAX; i++)
            if (ring.chunks[i].last <= done && ring.chunks[i].buffer.length >= bytes) ring.open = i;
        if (ring.open == SIZE_MAX) {
            id<MTLBuffer> buffer = [device_ newBufferWithLength:std::max(bytes, &ring == &private_ ? kPrivateChunkBytes : kChunkBytes)
                                                          options:options];
            if (!buffer) return {};
            ring_bytes_ += buffer.length;
            ring.chunks.push_back({buffer, 0, 0});
            ring.open = ring.chunks.size() - 1;
        }
        at = 0;
    }
    Chunk &chunk = ring.chunks[ring.open];
    chunk.used = at + bytes;
    chunk.last = pair_;
    return {chunk.buffer, at, nullptr};
}

void Commands::Trim() {
    const uint64_t done = done_;
    for (Ring *ring : {&shared_, &private_})
        for (size_t i = ring->chunks.size(); i-- > 0;) {
            const Chunk &chunk = ring->chunks[i];
            if (i == ring->open || chunk.last > done || chunk.last + kIdlePairs > pair_) continue;
            ring_bytes_ -= chunk.buffer.length;
            ring->chunks.erase(ring->chunks.begin() + ptrdiff_t(i));
            if (ring->open != SIZE_MAX && ring->open > i) ring->open--;
        }
}

Slice Commands::Take(uint64_t bytes, uint64_t alignment) {
    Slice slice = TakeFrom(shared_, bytes, alignment, MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined);
    if (slice.buffer) slice.bytes = static_cast<uint8_t *>(slice.buffer.contents) + slice.offset;
    return slice;
}

Slice Commands::TakePrivate(uint64_t bytes) { return TakeFrom(private_, bytes, 256, MTLResourceStorageModePrivate); }

GuestBuffers::GuestBuffers(id<MTLDevice> device, GuestMemory memory) : device_(device), memory_(memory) {}

GuestBuffers::Place GuestBuffers::Make(uint64_t address, uint64_t bytes) {
    id<MTLBuffer> buffer = [device_ newBufferWithBytesNoCopy:memory_.base + address
                                                      length:bytes
                                                     options:MTLResourceStorageModeShared
                                                 deallocator:nil];
    if (!buffer) {
        if (++refused_ <= 20) HeatLog("render", "no buffer for the game's memory at 0x%llx, %llu bytes", address, bytes);
        return {};
    }
    buffer.label = [NSString stringWithFormat:@"0x%llx", address];
    windows_[address] = {bytes, buffer};
    std::fill(std::begin(known_), std::end(known_), Known{});
    bytes_ += bytes;
    return {buffer, 0, bytes};
}

GuestBuffers::Place GuestBuffers::At(uint64_t address, uint64_t bytes) {
    bytes = std::min(bytes, kMostAsked);
    Known &known = known_[address >> kKnownShift & (std::size(known_) - 1)];
    if (address >= known.start && address < known.end && known.end - address >= bytes)
        return {known.buffer, address - known.start, known.end - address};
    auto at = windows_.upper_bound(address);
    Place found;
    if (at != windows_.begin()) {
        const auto &[start, window] = *std::prev(at);
        if (address - start < window.bytes) {
            found = {window.buffer, address - start, window.bytes - (address - start)};
            known = {start, start + window.bytes, window.buffer};
        }
    }
    if (found.available >= bytes) return found;

    // As much as is mapped around it, in steps, and with all of the buffers it reaches into.
    if (address < kPage || address >= memory_.size) return found;
    uint64_t start = address & ~(kWindow - 1), end = std::min(address + std::max<uint64_t>(bytes, 1), memory_.size);
    end = std::min((end + kWindow - 1) & ~(kWindow - 1), memory_.size & ~(kPage - 1));
    for (at = windows_.lower_bound(start); at != windows_.end() && at->first < end; ++at) end = std::max(end, at->first + at->second.bytes);
    at = windows_.upper_bound(start);
    if (at != windows_.begin() && std::prev(at)->first + std::prev(at)->second.bytes > start) start = std::prev(at)->first;
    memory_.Mapped(address, &start, &end);
    start = std::max((start + kPage - 1) & ~(kPage - 1), kPage), end &= ~(kPage - 1);
    if (address < start || address >= end) return found;
    if (found.buffer && end - address <= found.available) return found; // there is no more of it
    Drop(start, end - start);
    Place made = Make(start, end - start);
    if (!made.buffer) {
        // Only what is needed.
        start = address & ~(kPage - 1), end = std::min(end, (address + std::max<uint64_t>(bytes, 1) + kPage - 1) & ~(kPage - 1));
        made = Make(start, end - start);
    }
    return made.buffer ? Place{made.buffer, address - start, end - address} : made;
}

void GuestBuffers::Drop(uint64_t address, uint64_t bytes) {
    auto at = windows_.upper_bound(address);
    if (at != windows_.begin() && std::prev(at)->first + std::prev(at)->second.bytes > address) --at;
    while (at != windows_.end() && at->first < address + bytes) {
        bytes_ -= at->second.bytes;
        at = windows_.erase(at);
        std::fill(std::begin(known_), std::end(known_), Known{});
        replaced_ = true;
    }
}

} // namespace gpu

extern "C" void HeatTraceGPU(void) {
    const std::lock_guard guard(gpu::current_lock);
    if (gpu::current) gpu::current->Trace("the chip is stuck");
}
