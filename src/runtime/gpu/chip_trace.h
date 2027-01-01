// What of the sent work the graphics chip has begun and not finished. iOS names nothing when the chip hangs: all
// that was in it is "discarded because of another one". Only while the log takes details.
#pragma once
#import <Metal/Metal.h>

#include "../core/log.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace gpu {

class ChipTrace {
  public:
    struct Part {
        uint64_t pair = 0;
        bool before = false; // in the first command buffer of its pair
        std::string name;
        struct Program {
            uint64_t address;
            const void *groups; // of an indirect dispatch: the three numbers that the chip reads
        };
        std::vector<Program> programs; // that it dispatches, in order, each once in a row
        id<MTLCounterSampleBuffer> samples;
        uint64_t born = 0; // of `samples`, in the chip's time: older ones are not ours
        uint32_t first = 0, count = 0;
    };

    explicit ChipTrace(id<MTLDevice> device) : device_(device) {}

    // For the next encoder. Null: this chip can't.
    Part *Begin(uint64_t pair, uint64_t done, bool before, uint32_t count) {
        if (broken_) return nullptr;
        if (!open_ || used_ + count > kSamples) {
            MTLCounterSampleBufferDescriptor *d = [MTLCounterSampleBufferDescriptor new];
            if ([device_ supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary])
                for (id<MTLCounterSet> set in device_.counterSets)
                    if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) d.counterSet = set;
            d.sampleCount = kSamples;
            d.storageMode = MTLStorageModeShared;
            open_ = d.counterSet ? [device_ newCounterSampleBufferWithDescriptor:d error:nil] : nil;
            if (!open_) {
                broken_ = true;
                HeatLog("render", "no trace of the graphics chip: it has no times to give");
                return nullptr;
            }
            MTLTimestamp processor = 0;
            [device_ sampleTimestamps:&processor gpuTimestamp:&born_];
            used_ = 0;
        }
        const std::lock_guard guard(lock_);
        while (!parts_.empty() && parts_.front().pair <= done) parts_.pop_front();
        if (parts_.size() >= kMostParts) parts_.pop_front();
        parts_.push_back({pair, before, {}, {}, open_, born_, used_, count});
        used_ += count;
        return &parts_.back(); // stays there until its pair is done
    }
    void Name(Part *part, NSString *name) {
        const std::lock_guard guard(lock_);
        part->name = name.UTF8String ?: "";
    }
    void Program(Part *part, uint64_t address, const void *groups) {
        const std::lock_guard guard(lock_);
        if (part->programs.size() < 48 && (groups || part->programs.empty() || part->programs.back().address != address))
            part->programs.push_back({address, groups});
    }
    void set_look(bool (*look)(const void *from, void *to, size_t bytes)) { look_ = look; }

    // Writes to the log what is under way, on any thread. Not more often than every few seconds.
    void Report(const char *why) {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        std::deque<Part> parts;
        {
            // Not held while the driver is asked: the renderer needs it for each encoder.
            const std::lock_guard guard(lock_);
            if (reports_ >= kMostReports || now - reported_ < 5) return;
            reports_++, reported_ = now;
            parts = parts_;
        }
        uint32_t finished = 0, waiting = 0, said = 0;
        std::string next;
        HeatLog("trace", "%s: of %zu parts sent, these have begun and not ended:", why, parts.size());
        for (const Part &p : parts) {
            const std::vector<bool> reached = Reached(p);
            if (reached.empty()) continue;
            const bool begun = std::find(reached.begin(), reached.end(), true) != reached.end();
            // A pass whose vertices are done counts as open until its pixels are, too.
            const bool ended = reached.back() && std::find(reached.begin(), reached.end(), false) == reached.end();
            if (ended) finished++;
            else if (!begun) {
                if (!waiting++) next = Text(p);
            } else if (said++ < 24) {
                const char *at = p.count == 2   ? "begun"
                                 : !reached[1] ? "in its vertices"
                                 : !reached[2] ? "vertices done, pixels not begun"
                                               : "in its pixels";
                HeatLog("trace", "  %s: %s", Text(p).c_str(), at);
            }
        }
        HeatLog("trace", "  %u more of them, %u ended, %u not begun%s%s", said > 24 ? said - 24 : 0, finished, waiting, waiting ? ", first " : "", next.c_str());
    }

  private:
    static constexpr uint32_t kSamples = 4096, kMostReports = 6; // samples: the most that Metal takes
    static constexpr size_t kMostParts = 8192;

    // For each of its samples: whether the chip came there. Empty: not known.
    static std::vector<bool> Reached(const Part &p) {
        NSData *data = [p.samples resolveCounterRange:NSMakeRange(p.first, p.count)];
        if (data.length < p.count * sizeof(MTLCounterResultTimestamp)) return {};
        const auto *times = static_cast<const MTLCounterResultTimestamp *>(data.bytes);
        std::vector<bool> reached;
        for (uint32_t i = 0; i < p.count; i++) reached.push_back(times[i].timestamp != MTLCounterErrorValue && times[i].timestamp >= p.born && times[i].timestamp);
        return reached;
    }
    // Of indirect dispatches with the groups that are in memory now. Right numbers there, and the chip stuck in that
    // part: it has read them too early, or the program itself does not end.
    std::string Text(const Part &p) const {
        char text[96];
        snprintf(text, sizeof text, "%s %llu \"", p.before ? "before" : "main", (unsigned long long)p.pair);
        std::string all = text + p.name + "\"";
        if (!p.programs.empty()) all += ", programs";
        for (const Part::Program &program : p.programs) {
            snprintf(text, sizeof text, " 0x%llx", (unsigned long long)program.address), all += text;
            uint32_t groups[3];
            if (!program.groups || !look_) continue;
            if (look_(program.groups, groups, sizeof groups)) snprintf(text, sizeof text, " (%u x %u x %u groups)", groups[0], groups[1], groups[2]);
            else snprintf(text, sizeof text, " (groups not known)");
            all += text;
        }
        return all;
    }

    id<MTLDevice> device_;
    id<MTLCounterSampleBuffer> open_;
    MTLTimestamp born_ = 0;
    uint32_t used_ = 0;
    bool broken_ = false;
    bool (*look_)(const void *from, void *to, size_t bytes) = nullptr;
    std::mutex lock_; // of what follows
    std::deque<Part> parts_;
    uint32_t reports_ = 0;
    double reported_ = -1e9;
};

} // namespace gpu
