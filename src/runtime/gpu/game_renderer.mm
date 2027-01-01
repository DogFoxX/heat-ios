#include "game_renderer.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/profiler.h"
#include "../host/host.h"
#include "../kernel/memory.h"
#include "../video/screen.h"
#include "renderer.h"
#include "wait_limit.h"

#include <condition_variable>
#include <ctime>
#include <deque>
#include <mutex>
#include <os/proc.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sched.h>
#include <thread>
#include <unordered_set>

namespace gpu {
namespace {

constexpr uint32_t kRings = 64;
constexpr uint32_t kGraphicsInterrupt = 0x40; // rings: the number of their pipe
constexpr double kGiveUpWait = 2, kGiveUpRingWait = 10; // seconds
constexpr double kGiveUpPause = 2;
constexpr double kReportEach = 10;
constexpr double kWaitForScreen = 0.1;        // then the frame is not shown
constexpr uint32_t kMostErrors = 20;          // of command buffers

double Seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
double ThreadSeconds() { return double(clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID)) / 1e9; }

// Each thread that asks keeps its own list and gets it anew only when the game's memory changed. What it asked for
// last is found by the address: the renderer asks for every table and constant that a draw reads.
struct Runs {
    using Run = std::array<uint64_t, 2>;
    uint64_t generation = 0;
    std::vector<Run> filled;
    std::array<Run, 64> near = {}; // by the address in 4 MiB
};

void Mapped(uint64_t address, uint64_t *start, uint64_t *end) {
    static thread_local Runs all;
    static kernel::Memory &memory = kernel::Memory::Get();
    Runs &runs = all;
    if (memory.generation() != runs.generation) runs.filled = memory.Filled(&runs.generation), runs.near = {};
    Runs::Run &run = runs.near[address >> 22 & (runs.near.size() - 1)];
    if (address < run[0] || address >= run[1]) {
        const auto after = std::upper_bound(runs.filled.begin(), runs.filled.end(), address, [](uint64_t a, const Runs::Run &r) { return a < r[0]; });
        if (after == runs.filled.begin() || address >= (*std::prev(after))[1]) {
            *end = *start = address; // nothing is there
            return;
        }
        run = *std::prev(after);
    }
    *start = std::max(*start, run[0]);
    *end = std::min(*end, run[1]);
}

uint64_t MemorySize() { return kernel::Memory::Get().layout().game_end; }

const GuestMemory &GameMemory() {
    static const GuestMemory memory{guest::memory, MemorySize(), Mapped};
    return memory;
}

// The renderer needs a whole fast core. With a quality of service iOS lowers a thread's priority the more it runs:
// the busiest thread of all fell behind the game's seven for jobs and spent 30 to 45 % of its time on small cores, at
// half the speed. A fixed priority stays. Apple names this for the threads of games that draw.
void KeepPriority() {
    sched_param priority{};
    priority.sched_priority = sched_get_priority_max(SCHED_RR);
    const int error = pthread_setschedparam(pthread_self(), SCHED_RR, &priority);
    if (error) pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    HeatLog("render", "the renderer's thread: %s", error ? strerror(error) : "fixed priority");
}

bool ReadGame(void *, uint64_t address, void *out, uint64_t bytes) {
    const void *from = GameMemory().At(address, bytes);
    if (from) memcpy(out, from, bytes);
    return from;
}

// Reads ahead in what the game submits, for programs and pipelines that are new.
class ProgramFinder final : public CommandSink {
  public:
    ProgramFinder(GuestMemory memory, Renderer &renderer) : reader_(memory, *this), shaders_(renderer.shaders()) {}
    std::vector<ComingDraw> &draws() { return draws_; } // whose pipelines may be new

    void Read(Queue &queue, Submitted part) {
        if (reader_.Start(queue, part.address, part.words)) reader_.Run(queue);
        queue.buffers.clear();
    }

  private:
    void OnDraw(Queue &queue, const DrawCall &) override {
        const uint32_t *r = queue.registers.value;
        uint64_t key = r[kShaderStages];
        // The low half of the address of each kind of program; the high one is always 0.
        const auto add = [&key](uint32_t value) { key = (key ^ value) * 0x9E3779B97F4A7C15, key ^= key >> 29; };
        for (uint32_t at : {0x2C08u, 0x2C48u, 0x2C88u, 0x2CC8u, 0x2D08u, 0x2D48u}) add(r[at]);
        // And what a pipeline is made of besides its programs.
        for (uint32_t at : {kColorControl, kColorTargetMask, kShaderTargetMask, kDepthInfo, kStencilInfo, kDepthControl, kPrimitiveType}) add(r[at]);
        for (uint32_t i = 0; i < 8; i++)
            if (r[kColorTargetMask] >> 4 * i & 15) add(r[kColorTarget0 + 15 * i + 4]), add(r[kBlend0 + i]);
        if (!known_.insert(key).second) return;
        shaders_.ForDraw(queue.registers, &stages_);
        ComingDraw draw;
        if (FindPipeline(queue.registers, stages_, &draw)) draws_.push_back(draw);
    }
    void OnDispatch(Queue &queue, const DispatchCall &) override {
        if (known_.insert(uint64_t(queue.registers.value[kComputeRegisters + 0xC]) | 1ull << 63).second)
            shaders_.ForDispatch(queue.registers, &stages_);
    }

    CommandReader reader_;
    ShaderLibrary &shaders_;
    std::vector<ComingDraw> draws_;
    std::unordered_set<uint64_t> known_;
    std::vector<ShaderStage> stages_;
};

// Flips that are not shown are done before earlier ones that wait for their turn.
class FlipOrder {
  public:
    void Done(uint64_t number, void (*done)(void *), void *argument) {
        const std::lock_guard guard(lock_);
        ready_[number] = {done, argument};
        for (; !ready_.empty() && ready_.begin()->first == next_; next_++) {
            const auto [call, with] = ready_.begin()->second;
            ready_.erase(ready_.begin());
            if (call) call(with);
        }
    }

  private:
    std::mutex lock_;
    uint64_t next_ = 0;
    std::map<uint64_t, std::pair<void (*)(void *), void *>> ready_;
};

class Game final : public GameRenderer, private Host {
  public:
    Game()
        : memory_(GameMemory()),
          renderer_(screen_.device(), memory_, ReadGame, *this),
          finder_(memory_, renderer_) {
        renderer_.commands().set_on_done([this] {
            const double worked = renderer_.commands().worked();
            screen_.AddGraphicsTime(worked - std::exchange(told_worked_, worked));
            LookAgain();
        });
        renderer_.commands().set_diagnose(HeatLogIsDebug());
        renderer_.commands().set_look(host::Look);
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, 8 << 20); // translating programs needs it
        void *(*run)(void *) = [](void *self) -> void * {
            pthread_setname_np("heat renderer");
            KeepPriority();
            HeatProfileThisThread("the renderer's thread", 1);
            static_cast<Game *>(self)->Loop();
            return nullptr;
        };
        const int error = pthread_create(&thread_, &attributes, run, this);
        pthread_attr_destroy(&attributes);
        if (error) HeatLog("render", "no thread for the renderer: %s", strerror(error));
        runs_ = !error;
    }

    void Finish() {
        {
            const std::lock_guard guard(lock_);
            end_ = true, pause_ = false;
        }
        wake_.notify_one();
        if (std::exchange(runs_, false)) pthread_join(thread_, nullptr);
        @autoreleasepool {
            Commands &commands = renderer_.commands();
            commands.Wait();
            while (!commands.idle()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); // Metal tells of it a little later
            commands.settled();
            screen_.Finish();
        }
    }

    bool gave_up() const { return gave_up_; }

    void Graphics(std::vector<Submitted> buffers) override {
        // The first after a flip looks closely; the others are of the same frame.
        const auto early = early_.Take(new_frame_.exchange(false), [this](uint64_t address, uint64_t bytes) {
            return memory_.Readable(address, bytes) == bytes ? memory_.base + address : nullptr;
        });
        Add([this, early, buffers = std::move(buffers)] {
            renderer_.Then(graphics_, [this, early] { renderer_.textures().set_early(early); });
            for (const Submitted &part : buffers) finder_.Read(ahead_, part);
            CompileNew();
            for (const Submitted &part : buffers) renderer_.Run(graphics_, part.address, part.words);
        });
    }

    void Compute(uint32_t slot, uint32_t pipe, Submitted part, uint32_t *read_position, uint32_t end) override {
        if (slot >= kRings) return;
        Add([=, this] {
            Ring &ring = RingAt(slot);
            ring.pipe = pipe;
            finder_.Read(ring.ahead, part);
            CompileNew();
            renderer_.Run(ring.queue, part.address, part.words);
            if (read_position)
                renderer_.Then(ring.queue, [=] { __atomic_store_n(read_position, end, __ATOMIC_RELEASE); });
        });
    }

    void Present(const Flip &flip) override {
        new_frame_ = true;
        Add([=, this] { renderer_.Then(graphics_, [=, this] { Show(flip); }); });
    }

    void Forget(uint32_t slot) override {
        if (slot >= kRings) return;
        std::mutex lock;
        std::condition_variable over;
        bool done = false;
        Add([&, this] {
            if (rings_[slot]) renderer_.Forget(rings_[slot]->queue);
            rings_[slot].reset();
            const std::lock_guard guard(lock);
            done = true;
            over.notify_one();
        });
        std::unique_lock guard(lock);
        over.wait(guard, [&] { return done; });
    }

    void MemoryWritten(uint64_t address, uint64_t bytes) override {
        const std::lock_guard guard(lock_);
        changes_.push_back({address, bytes, false});
    }

    void MemoryMapped(uint64_t address, uint64_t bytes) override {
        const std::lock_guard guard(lock_);
        changes_.push_back({address, bytes, true});
    }

    void LookAgain() override {
        {
            const std::lock_guard guard(lock_);
            look_ = true;
        }
        wake_.notify_one();
    }

    void Pause(bool on) override {
        const double start = Seconds();
        std::unique_lock guard(lock_);
        pause_ = on;
        wake_.notify_one();
        if (!on) return;
        const bool stands = stands_.wait_for(guard, std::chrono::duration<double>(kGiveUpPause), [this] { return standing_; });
        guard.unlock();
        while (stands && !renderer_.commands().idle() && Seconds() - start < kGiveUpPause) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        HeatLog("render", "the renderer %s after %.0f ms", !stands ? "did not stop" : renderer_.commands().idle() ? "stands" : "still has work",
                (Seconds() - start) * 1000);
    }

  private:
    struct Ring {
        Queue queue, ahead;
        uint32_t pipe = 0;
    };
    // Its registers take much memory, and the game uses few of the rings.
    Ring &RingAt(uint32_t slot) {
        std::unique_ptr<Ring> &ring = rings_[slot];
        if (!ring) {
            ring = std::make_unique<Ring>();
            ring->queue.graphics = ring->ahead.graphics = false;
            ring->queue.slot = ring->ahead.slot = slot;
        }
        return *ring;
    }
    struct Change {
        uint64_t address, bytes;
        bool mapped;
    };

    void Add(std::function<void()> work) {
        {
            const std::lock_guard guard(lock_);
            work_.push_back(std::move(work));
        }
        wake_.notify_one();
    }

    void Loop() {
        report_at_ = Seconds() + kReportEach;
        for (bool waits = false;;) {
            std::function<void()> work;
            std::vector<Change> changes;
            {
                std::unique_lock guard(lock_);
                if (pause_) {
                    standing_ = true;
                    stands_.notify_all();
                    wake_.wait(guard, [this] { return !pause_ || end_; });
                    standing_ = false;
                    look_ = true; // for what was missed
                }
                const auto something = [this] { return look_ || pause_ || end_ || !work_.empty(); };
                const double before = Seconds();
                // Values that the game itself writes come without notice.
                if (waits) wake_.wait_for(guard, std::chrono::milliseconds(1), something);
                else wake_.wait(guard, something);
                (waits ? signal_seconds_ : idle_seconds_) += Seconds() - before;
                if (end_) return;
                look_ = false;
                changes.swap(changes_);
                if (!work_.empty()) {
                    work = std::move(work_.front());
                    work_.pop_front();
                }
            }
            const double start = ThreadSeconds();
            @autoreleasepool {
                for (const Change &change : changes) {
                    if (change.mapped) renderer_.MemoryMapped(change.address, change.bytes);
                    else renderer_.MemoryChanged(change.address, change.bytes);
                }
                if (work) work();
                waits = renderer_.Continue(false);
                if (waits) waits = CheckWaits();
                else limit_.Start();
                bool more;
                {
                    const std::lock_guard guard(lock_);
                    more = !work_.empty() && !pause_;
                }
                if (!more && !renderer_.commands().empty()) renderer_.commands().Commit();
                busy_ += ThreadSeconds() - start;
                if (Seconds() >= report_at_) Report();
            }
        }
    }

    // Gives up on a wait after some time: better a wrong picture than none. Returns whether any is left.
    bool CheckWaits() {
        Wait wait;
        bool graphics = false;
        if (!renderer_.submissions().Waiting(&wait, &graphics)) return false;
        if (wait.address != wait_.address || wait.reference != wait_.reference) {
            wait_ = wait;
            limit_.Start();
        }
        const Commands &commands = renderer_.commands();
        if (!limit_.Look(Seconds(), commands.done(), commands.idle(), graphics ? kGiveUpWait : kGiveUpRingWait)) return true;
        if (forced_++ < 20) {
            const auto *value = static_cast<const uint32_t *>(memory_.At(wait.address, 4));
            HeatLog("render", "%s waited %.0f s for 0x%llx (is 0x%x, function %u, 0x%x of 0x%x): goes on without",
                    graphics ? "the graphics queue" : "a compute queue", limit_.waited(), wait.address, value ? *value : 0,
                    wait.function, wait.reference, wait.mask);
        }
        limit_.Start();
        return renderer_.Continue(true);
    }

    void CompileNew() {
        std::vector<ShaderProgram *> programs;
        renderer_.shaders().TakeNew(&programs);
        std::vector<ComingDraw> &draws = finder_.draws();
        if (programs.empty() && draws.empty()) return;
        const double start = Seconds();
        if (!programs.empty()) renderer_.pipelines().Prepare(programs, [] {});
        renderer_.pipelines().Prepare(draws);
        draws.clear();
        compiled_ += uint32_t(programs.size());
        compile_seconds_ += Seconds() - start;
    }

    void OnSignal(const Queue &queue, const Signal &signal) override {
        const uint32_t interrupt = queue.graphics ? kGraphicsInterrupt : rings_[queue.slot]->pipe;
        const Signal::Value kind = signal.kind;
        const bool four = kind == Signal::k32Bits;
        void *to = kind == Signal::kNothing ? nullptr : memory_.At(signal.address & (four ? ~3ull : ~7ull), four ? 4 : 8);
        const uint64_t value = signal.value;
        const bool interrupts = signal.interrupt;
        if (!to && !interrupts) return;
        // The game finds out with the chip's clock how long a frame took, and draws at a lower resolution if
        // that was too long. Only the time that the chip worked counts, not when it waited for us.
        const bool before = renderer_.commands().Fresh();
        renderer_.commands().Then([=, this] {
            uint64_t now = value;
            if (kind == Signal::kClock) now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / uint64_t(1e9 / kClockRate);
            if (kind == Signal::kChipClock)
                now = 1 + uint64_t((before ? renderer_.commands().worked_before() : renderer_.commands().worked()) * kChipClockRate);
            if (to && four) __atomic_store_n(static_cast<uint32_t *>(to), uint32_t(now), __ATOMIC_RELEASE);
            else if (to) __atomic_store_n(static_cast<uint64_t *>(to), now, __ATOMIC_RELEASE);
            if (interrupts) Interrupt(interrupt);
        });
    }

    void Show(const Flip &flip) {
        if (flip.reached) flip.reached(flip.argument);
        const uint64_t number = flips_++;
        id<MTLTexture> to = screen_.Take(flip.width, flip.height);
        if (!to && screen_.WaitForOne(kWaitForScreen)) to = screen_.Take(flip.width, flip.height);
        const auto done = [this, number, flip] { order_.Done(number, flip.done, flip.argument); };
        if (to) {
            if (!renderer_.Show(flip.address, flip.format, to) && missing_++ < 5)
                HeatLog("render", "flip %llu: nothing was drawn at 0x%llx (%ux%u, format 0x%x)", number, flip.address, flip.width,
                        flip.height, flip.format);
            const Renderer::World world = renderer_.TakeWorld();
            renderer_.commands().Then([this, to, done, world] { screen_.Show(to, {world.width, world.height, world.enlarged, world.failed}, done); });
        } else {
            dropped_++;
            renderer_.commands().Then(done);
        }
        renderer_.Present(flip.address);
        renderer_.set_enlarges_to(screen_.enlarges_to());
        std::map<uint64_t, uint64_t> films;
        if (renderer_.textures().TakeFilms(&films)) early_.Watch(films);
    }

    void Report() {
        const double now = Seconds(), seconds = now - report_at_ + kReportEach;
        report_at_ = now + kReportEach;
        const Commands::Use use = renderer_.commands().TakeUse();
        const Renderer::Counts counts = renderer_.TakeCounts();
        errors_ += use.errors;
        const uint64_t frames = flips_ - reported_flips_;
        const double each = double(std::max<uint64_t>(1, frames));
        HeatLogDebug("render", "%.1f fps; each frame %.1f ms of the processor (%.1f for programs, %.1f for textures), %.1f ms of the graphics "
                     "chip, %.0f draws, %.0f dispatches, %.0f passes, %.1f pairs of command buffers, %.0f patches, %.0f jobs with %.0f waits, %.1f encoders ended for indirect ones, %.0f moves of memory",
                     double(frames) / seconds, busy_ * 1000 / each, counts.shader_seconds * 1000 / each,
                     counts.texture_seconds * 1000 / each, use.seconds * 1000 / each, counts.draws / each, counts.dispatches / each,
                     counts.passes / each, use.pairs / each, counts.patches / each, counts.jobs / each, counts.barriers / each, counts.splits / each, counts.moves / each);
        if (HeatLogIsDebug()) HeatLogCores();
        const PipelineCache::Use built = PipelineCache::Shared().TakeUse();
        HeatLogDebug("render", "of %.1f s: %.1f s without work, %.1f s for signals, %.1f s for the graphics chip, %.1f s for programs and "
                     "pipelines (%u built, the longest %.0f ms, %u there already)", seconds, idle_seconds_, signal_seconds_,
                     renderer_.textures().TakeWaited(), compile_seconds_, built.built, built.longest * 1000, built.found);
        idle_seconds_ = signal_seconds_ = 0;
        if (compiled_ || counts.unmet || use.errors || dropped_ || missing_)
            HeatLogDebug("render", "%u programs compiled in %.1f s, %u waits given up, %u errors, %u flips not shown, %u without a picture",
                         compiled_, compile_seconds_, counts.unmet, use.errors, dropped_, missing_);
        for (const auto &[reason, count] : counts.left_out) {
            if (said_.insert(reason).second) HeatLog("render", "left out: %s, %u times", reason, count);
            else HeatLogDebug("render", "left out: %s, %u times", reason, count);
        }
        if (HeatLogIsDebug() && ++reports_ % 3 == 1) {
            renderer_.textures().LogUse();
            renderer_.pipelines().LogUse();
            HeatLogDebug("render", "the game's memory: %llu MiB in %zu buffers; for one frame's data %llu MiB; %zu MiB left",
                         renderer_.memory_bytes() >> 20, renderer_.memory_windows(), renderer_.commands().ring_bytes() >> 20,
                         os_proc_available_memory() >> 20);
        }
        if (errors_ >= kMostErrors && !gave_up_) {
            HeatLog("render", "%u command buffers failed", errors_);
            gave_up_ = true;
        }
        busy_ = compile_seconds_ = 0;
        compiled_ = dropped_ = 0;
        reported_flips_ = flips_;
    }

    const GuestMemory memory_;
    video::Screen &screen_ = video::Screen::Shared();
    double told_worked_ = 0; // seconds; of the thread that says what is done
    pthread_t thread_ = nullptr;
    bool runs_ = false;
    std::mutex lock_; // of the next nine
    std::condition_variable wake_;
    std::deque<std::function<void()>> work_;
    std::vector<Change> changes_;
    bool look_ = false, pause_ = false, standing_ = false, end_ = false;
    std::condition_variable stands_;

    CopyEarly early_;
    std::atomic<bool> new_frame_{true};

    // Everything else is the renderer's thread's.
    Renderer renderer_;
    ProgramFinder finder_;
    Queue graphics_, ahead_;
    std::unique_ptr<Ring> rings_[kRings];
    FlipOrder order_;
    uint64_t flips_ = 0, reported_flips_ = 0;
    Wait wait_;
    WaitLimit limit_;
    double report_at_ = 0, busy_ = 0, compile_seconds_ = 0, idle_seconds_ = 0, signal_seconds_ = 0;
    uint32_t forced_ = 0, compiled_ = 0, dropped_ = 0, missing_ = 0, errors_ = 0, reports_ = 0;
    std::unordered_set<std::string> said_;
    std::atomic<bool> gave_up_{false};
};

std::atomic<Game *> game;

} // namespace

GameRenderer &GameRenderer::Start() {
    if (Game *running = game) return *running;
    static std::mutex lock;
    const std::lock_guard guard(lock);
    if (!game) {
        game = new Game;
        HeatLog("render", "Heat's own renderer draws, %zu MiB left", os_proc_available_memory() >> 20);
    }
    return *game;
}

void GameRenderer::Stop() {
    Game *running = game;
    if (!running) return;
    const double start = Seconds();
    @autoreleasepool {
        running->Finish();
        game = nullptr; // what it still told the game went through this
        delete running;
    }
    HeatLog("render", "the renderer has ended, after %.0f ms", (Seconds() - start) * 1000);
}

GameRenderer *GameRenderer::Running() {
    Game *running = game;
    return running && !running->gave_up() ? running : nullptr;
}

} // namespace gpu
