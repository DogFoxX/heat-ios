// The one queue of our renderer and what goes into it, in the game's order. Metal itself keeps track
// of which work has to wait for which, so there is nothing two queues could wait for each other with.
#pragma once
#import <Metal/Metal.h>

#include "chip_trace.h"
#include "guest_memory.h"

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gpu {

struct Slice {
    id<MTLBuffer> buffer = nil;
    uint64_t offset = 0;
    uint8_t *bytes = nullptr; // null: only for the graphics chip
};

// The game's memory as Metal buffers, without copying it.
class GuestBuffers {
  public:
    // It makes them as they are asked for, of what the game has mapped then.
    GuestBuffers(id<MTLDevice> device, GuestMemory memory);

    struct Place {
        id<MTLBuffer> buffer; // nil: not the game's memory. Kept, as the next At() can replace it
        uint64_t offset = 0, available = 0;
    };
    // One buffer that holds all of these bytes, or as many of them as there are.
    Place At(uint64_t address, uint64_t bytes);
    // The game mapped or gave back this memory: the buffers may show what was there before.
    void Drop(uint64_t address, uint64_t bytes);
    // Whether a buffer took the place of another since the last call. Work that uses the new one does
    // not wait for work that uses the old one, see Commands::Order().
    bool TakeReplaced() { return std::exchange(replaced_, false); }
    uint64_t bytes() const { return bytes_; }
    size_t count() const { return windows_.size(); }

  private:
    struct Window {
        uint64_t bytes;
        id<MTLBuffer> buffer;
    };
    Place Make(uint64_t address, uint64_t bytes);

    id<MTLDevice> device_;
    GuestMemory memory_;
    std::map<uint64_t, Window> windows_;
    // Where the last questions were answered from, by address: a frame has 20,000.
    struct Known {
        uint64_t start = 0, end = 0;
        __unsafe_unretained id<MTLBuffer> buffer = nil;
    } known_[256];
    static constexpr uint32_t kKnownShift = 18;
    uint64_t bytes_ = 0;
    bool replaced_ = false;
    uint32_t refused_ = 0;
};

// Two command buffers are open at any time: work goes into the second one, and what can be done
// before all of that (filling new textures, the first stage of patches) into the first, so that it
// does not interrupt a render pass. The second stage of patches has one between them: so all of the
// first stages run side by side, then all of the second ones, and not one little job after the other.
class Commands {
  public:
    explicit Commands(id<MTLDevice> device);
    ~Commands();

    // `what`: for the times of the parts of a frame in the log. A pass with several goes by all of them.
    id<MTLBlitCommandEncoder> Blit(NSString *what);
    // Its dispatches run side by side: whoever adds one that needs another sets a barrier, see job_order.h.
    id<MTLComputeCommandEncoder> Compute();
    id<MTLRenderCommandEncoder> Render(MTLRenderPassDescriptor *pass, NSString *name);
    void End();                     // of the open pass
    // A few words that the game writes to its memory between two draws. They wait until something
    // reads them, a copy is made or the pair goes off, so that they do not end the pass for nothing.
    void Write(uint64_t address, const GuestBuffers::Place &to, const Slice &from, uint64_t bytes);
    // Whether some that wait lie there: whoever reads or writes that memory calls Settle() before.
    bool Waits(uint64_t address, uint64_t bytes) const;
    void Settle() { if (!waiting_.empty()) Blit(@"writes to memory"); }
    id<MTLBlitCommandEncoder> BlitBefore();
    // What goes into one of these two runs side by side: no job may need another one of the same encoder.
    id<MTLComputeCommandEncoder> ComputeBefore();
    id<MTLComputeCommandEncoder> ComputeBetween(); // after all that is before, still before the second one
    // Nothing is finished in the second one yet, so work in the first may use what anything before
    // the open pass made.
    bool Fresh() const { return !ended_; }

    uint64_t pair() const { return pair_; }       // number of the open command buffers
    uint64_t encoder() const { return encoder_; } // number of the last encoder, 0 once it has ended
    uint64_t encoder_before() const { return encoder_before_; } // the same of the first one
    uint64_t encoder_between() const { return encoder_between_; }
    uint32_t ended() const { return ended_; }     // encoders finished in the second one
    bool empty() const { return !used_ && !used_before_ && then_.empty() && waiting_.empty(); } // nothing to commit
    bool idle() const { return done_ + 1 >= pair_; }
    uint64_t done() const { return done_; }       // this pair and all before it are done
    // The same, and what was to be called after them has been.
    uint64_t settled() {
        const std::lock_guard guard(order_);
        return done_;
    }
    void Commit();
    void Wait();                                  // commits, then until everything is done
    // Commits, and nothing that comes now begins before all of that is done. For when Metal can't
    // know that two buffers are the same memory.
    void Order();
    // Called on another thread once the open pair is done, one after the other in this order.
    void Then(std::function<void()> work) { then_.push_back(std::move(work)); }
    // Called on that thread after each pair.
    void set_on_done(std::function<void()> call) { on_done_ = std::move(call); }
    // The second command buffer, with no pass open: to add what is not an encoder.
    id<MTLCommandBuffer> Main();
    // What the open encoder does, for the log and Xcode.
    void Name(NSString *name) { open_.label = name; }

    // Memory that lives until the open command buffers are done.
    Slice Take(uint64_t bytes, uint64_t alignment = 16);
    Slice TakePrivate(uint64_t bytes);            // starts at a multiple of 256

    // A change to memory by the open pair, in the order of the calls. iOS throws away all work of a
    // chip that hung, but tells the game that it is done. `repair` gets the changes of such a pair
    // before that, on another thread.
    struct Change {
        uint64_t target, bytes, source; // source 0: `value` over and over
        uint32_t value;
    };
    void Note(const Change &change) { changes_.push_back(change); }
    void set_repair(std::function<void(const std::vector<Change> &)> repair) { repair_ = std::move(repair); }
    // The first pair that failed since the last call, 0: none did.
    uint64_t TakeLost() { return lost_.exchange(0); }

    // Names the encoder that an error happens in; costs time on the graphics chip.
    void set_diagnose(bool on) { diagnose_ = on; }
    bool diagnoses() const { return diagnose_; }
    // For the log, should the chip hang: a program that the open encoder dispatches.
    // `groups`: where the chip reads how many there are, of an indirect one.
    void Dispatches(uint64_t program, const void *groups = nullptr) {
        if (traced_) trace_.Program(traced_, program, groups);
    }
    // Copies memory that may be gone by now, for that log.
    void set_look(bool (*look)(const void *from, void *to, size_t bytes)) { trace_.set_look(look); }
    // To the log: what the chip is at. On any thread.
    void Trace(const char *why) { trace_.Report(why); }
    bool computes() const { return kind_ == kCompute; } // the open encoder is one for dispatches
    bool draws() const { return kind_ == kRender; }      // or a pass
    // Since the last call: seconds in which the graphics chip worked on any of it, passes, errors.
    struct Use {
        double seconds = 0;
        uint32_t pairs = 0, passes = 0, encoders = 0, errors = 0;
    };
    Use TakeUse();
    double worked() const { return worked_; } // seconds since the start
    // The same before the pair whose work, given to Then(), runs now. Only for that work.
    double worked_before() const { return worked_before_; }
    // Takes the time of every encoder. Only with set_timed(true); then each dispatch should have its own.
    void set_timed(bool on);
    bool timed() const { return timed_; }
    struct Timed {
        std::string name;
        double seconds = 0;
        uint32_t count = 0;
    };
    std::vector<Timed> TakeTimes(); // by name, slowest first; after Wait()
    uint64_t ring_bytes() const { return ring_bytes_; }
    // Gives back what loading a place needed and nothing has used since. Once per picture.
    void Trim();

  private:
    struct Chunk {
        id<MTLBuffer> buffer;
        uint64_t used, last; // last: number of the pair that uses it
    };
    struct Ring {
        std::vector<Chunk> chunks;
        size_t open = SIZE_MAX;
    };
    void Begin();
    struct After {
        std::vector<std::function<void()>> then;
        std::vector<Change> changes;
        bool failed = false;
    };
    void Done(uint64_t pair, After after);
    void Finished(id<MTLCommandBuffer> buffer, uint64_t pair);
    id<MTLCommandBuffer> NewBuffer(NSString *name);
    struct Written {
        uint64_t address, bytes;
        id<MTLBuffer> to, from;
        uint64_t to_offset, from_offset;
    };
    void Encode(const Written &written);
    std::vector<Written> waiting_;
    uint64_t waiting_pages_[16] = {}; // a bit for each page that has some, by the end of its number
    void Send(id<MTLCommandBuffer> buffer, bool last); // last: the pair is done with it
    bool TakeSamples(uint32_t count, id<MTLCounterSampleBuffer> *buffer, uint32_t *first, bool before = false);
    Slice TakeFrom(Ring &ring, uint64_t bytes, uint64_t alignment, MTLResourceOptions options);

    id<MTLDevice> device_;
    id<MTLCommandQueue> queue_;
    id<MTLCommandBuffer> before_, between_, main_; // between_: nil until something needs it
    id<MTLCommandEncoder> open_, open_before_, open_between_;
    enum Kind { kNone, kBlit, kCompute, kRender } kind_ = kNone, kind_before_ = kNone;
    bool diagnose_ = false, timed_ = false;
    bool used_ = false, used_before_ = false; // the open pair has something in it
    struct Samples {
        id<MTLCounterSampleBuffer> buffer;
        uint32_t used = 0;
    };
    struct Sampled {
        id<MTLCommandEncoder> encoder;
        size_t buffer;
        uint32_t first, count;
    };
    // Says of an encoder that was just made which samples it got, and of one that ends what it was.
    void Opened(id<MTLCommandEncoder> encoder, id<MTLCounterSampleBuffer> samples, bool before);
    void Ends(bool before);
    void EndBetween();
    ChipTrace trace_;
    ChipTrace::Part *taken_ = nullptr, *traced_ = nullptr, *traced_before_ = nullptr, *traced_between_ = nullptr;
    std::vector<Samples> samples_;
    std::vector<Sampled> sampled_;
    MTLTimestamp processor_start_ = 0, graphics_start_ = 0;
    uint32_t ended_ = 0;
    uint64_t pair_ = 0, encoder_ = 0, encoder_before_ = 0, encoder_between_ = 0, encoders_ = 0;
    std::atomic<uint64_t> done_{0};
    std::atomic<uint32_t> running_{0}; // command buffers whose handler has not returned
    std::vector<std::function<void()>> then_;
    std::vector<Change> changes_;
    std::function<void(const std::vector<Change> &)> repair_;
    std::atomic<uint64_t> lost_{0};
    std::function<void()> on_done_;
    std::mutex order_; // of what follows, held while `then_` runs
    std::map<uint64_t, After> early_; // done before one that came earlier
    id<MTLEvent> event_;
    uint64_t events_ = 0;
    id<MTLCommandBuffer> last_;
    Ring shared_, private_;
    uint64_t ring_bytes_ = 0;
    std::mutex lock_; // of what follows
    Use use_;
    std::vector<std::pair<double, double>> times_;
    double busy_until_ = 0;
    std::atomic<double> worked_{0};
    double worked_before_ = 0, worked_until_ = 0; // held by order_
    std::vector<uint64_t> failed_; // pairs
};

} // namespace gpu
