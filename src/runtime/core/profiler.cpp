#include "profiler.h"

#include "function_starts.h"
#include "log.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <utility>
#include <string>
#include <thread>
#include <unordered_map>

extern "C" const mach_header_64 __dso_handle; // the start of the app, also inside LiveContainer

namespace {

constexpr auto kEach = std::chrono::microseconds(5300); // not in step with the frames
constexpr double kReportEach = 30;
constexpr int kDeepest = 48, kShown = 28, kThreads = 10;
constexpr uint64_t kAddress = (1ull << 39) - 1; // without a pointer's signature

struct Watched {
    mach_port_t thread;
    uintptr_t low, high; // its stack
    std::string name;    // for the log
    bool all;            // also reports the busiest threads
};

double Seconds() { return double(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) / 1e9; }

class Profiler {
  public:
    explicit Profiler(const Watched &watched) : watched_(watched) {}

    void Loop() {
        ReadStarts(&__dso_handle);
        for (double next = Seconds() + kReportEach;;) {
            std::this_thread::sleep_for(kEach);
            if (!HeatLogIsDebug()) {
                if (pthread_from_mach_thread_np(watched_.thread)) continue;
                break;
            }
            if (!Sample()) break;
            if (Seconds() < next) continue;
            next = Seconds() + kReportEach;
            Report();
        }
        mach_port_deallocate(mach_task_self(), watched_.thread); // the thread has ended
    }

  private:
    struct Count {
        uint32_t self = 0, inside = 0; // samples
    };

    void ReadStarts(const mach_header_64 *header) {
        image_ = reinterpret_cast<uintptr_t>(header);
        const auto *command = reinterpret_cast<const load_command *>(header + 1);
        uint64_t text = 0, linkedit = 0;
        const linkedit_data_command *starts = nullptr;
        for (uint32_t i = 0; i < header->ncmds; i++) {
            if (command->cmd == LC_SEGMENT_64) {
                const auto *segment = reinterpret_cast<const segment_command_64 *>(command);
                if (!strcmp(segment->segname, SEG_TEXT)) text = segment->vmaddr;
                if (!strcmp(segment->segname, SEG_LINKEDIT)) linkedit = segment->vmaddr - segment->fileoff;
                if (segment->initprot & VM_PROT_EXECUTE) end_ = segment->vmaddr + segment->vmsize;
            } else if (command->cmd == LC_FUNCTION_STARTS) {
                starts = reinterpret_cast<const linkedit_data_command *>(command);
            }
            command = reinterpret_cast<const load_command *>(reinterpret_cast<const uint8_t *>(command) + command->cmdsize);
        }
        end_ = end_ - text + image_;
        if (starts && linkedit) starts_.Read(reinterpret_cast<const uint8_t *>(image_ + linkedit - text + starts->dataoff), starts->datasize);
    }

    // While the thread stands still it may hold any lock, so nothing here may allocate or call out.
    int Look(uintptr_t *frames) {
        if (thread_suspend(watched_.thread) != KERN_SUCCESS) return 0;
        arm_thread_state64_t state;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        int found = 0;
        if (thread_get_state(watched_.thread, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &count) == KERN_SUCCESS) {
            frames[found++] = uintptr_t(__darwin_arm_thread_state64_get_pc(state)) & kAddress;
            // The caller of a function without a frame of its own (yet).
            const uintptr_t link = uintptr_t(__darwin_arm_thread_state64_get_lr(state)) & kAddress;
            uintptr_t frame = uintptr_t(__darwin_arm_thread_state64_get_fp(state));
            if (link) frames[found++] = link;
            while (found < kDeepest && frame >= watched_.low && frame + 16 <= watched_.high && !(frame & 15)) {
                const auto *pair = reinterpret_cast<const uintptr_t *>(frame);
                if (const uintptr_t back = pair[1] & kAddress) frames[found++] = back;
                else break;
                if (pair[0] <= frame) break;
                frame = pair[0];
            }
        }
        thread_resume(watched_.thread);
        return found;
    }

    bool Sample() { // false: the thread is gone
        thread_basic_info info;
        mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
        if (thread_info(watched_.thread, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS) return false;
        samples_++;
        if (info.run_state != TH_STATE_RUNNING) return true;
        uintptr_t frames[kDeepest + 1];
        const int found = Look(frames);
        if (!found) return true;
        busy_++;
        uintptr_t seen[kDeepest + 1];
        int functions = 0;
        for (int i = 0; i < found; i++) {
            const uintptr_t function = Function(frames[i] - (i ? 4 : 0));
            if (!i) counts_[function].self++;
            if (std::find(seen, seen + functions, function) != seen + functions) continue;
            seen[functions++] = function;
            counts_[function].inside++;
        }
        return true;
    }

    uintptr_t Function(uintptr_t code) {
        if (code >= image_ && code < end_) return image_ + starts_.Find(code - image_);
        // Finding a name is slow, and the same places come again.
        const auto [at, added] = system_.try_emplace(code, code);
        Dl_info info;
        if (added && dladdr(reinterpret_cast<void *>(code), &info) && info.dli_saddr)
            at->second = reinterpret_cast<uintptr_t>(info.dli_saddr) & kAddress;
        return at->second;
    }

    std::string Name(uintptr_t function) const {
        char text[160];
        if (function >= image_ && function < end_) {
            snprintf(text, sizeof text, "0x%lx", function - image_ + 0x100000000);
            return text;
        }
        Dl_info info;
        if (!dladdr(reinterpret_cast<void *>(function), &info) || !info.dli_fname) return "?";
        const char *file = strrchr(info.dli_fname, '/');
        snprintf(text, sizeof text, "%.90s (%.40s)", info.dli_sname ? info.dli_sname : "?", file ? file + 1 : info.dli_fname);
        return text;
    }

    void List(const char *what, uint32_t Count::*which) {
        std::vector<std::pair<uint32_t, uintptr_t>> order;
        for (const auto &[function, count] : counts_)
            if (count.*which) order.emplace_back(count.*which, function);
        const size_t shown = std::min<size_t>(kShown, order.size());
        std::partial_sort(order.begin(), order.begin() + ptrdiff_t(shown), order.end(), std::greater<>());
        for (size_t i = 0; i < shown; i++)
            HeatLogDebug("profile", "%s %5.1f %% %s", what, order[i].first * 100.0 / busy_, Name(order[i].second).c_str());
    }

    void Report() {
        if (busy_) {
            HeatLogDebug("profile", "%s was busy in %.0f %% of %u looks", watched_.name.c_str(), busy_ * 100.0 / samples_, samples_);
            List("self  ", &Count::self);
            List("inside", &Count::inside);
        }
        counts_.clear();
        if (system_.size() > 20000) system_.clear();
        samples_ = busy_ = 0;
        if (watched_.all) Threads();
    }

    void Threads() {
        const double now = Seconds();
        thread_act_array_t threads;
        mach_msg_type_number_t count;
        if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return;
        std::unordered_map<uint64_t, double> times;
        std::vector<std::pair<double, std::string>> busiest;
        for (mach_msg_type_number_t i = 0; i < count; i++) {
            thread_basic_info info;
            thread_identifier_info id;
            mach_msg_type_number_t size = THREAD_BASIC_INFO_COUNT, id_size = THREAD_IDENTIFIER_INFO_COUNT;
            if (thread_info(threads[i], THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &size) == KERN_SUCCESS &&
                thread_info(threads[i], THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&id), &id_size) == KERN_SUCCESS) {
                const double used = info.user_time.seconds + info.system_time.seconds +
                                    (info.user_time.microseconds + info.system_time.microseconds) / 1e6;
                times[id.thread_id] = used;
                const auto before = times_.find(id.thread_id);
                char name[64] = "";
                if (const pthread_t thread = pthread_from_mach_thread_np(threads[i])) pthread_getname_np(thread, name, sizeof name);
                char text[96];
                snprintf(text, sizeof text, "%s", name[0] ? name : ("thread " + std::to_string(id.thread_id)).c_str());
                busiest.emplace_back(used - (before == times_.end() ? 0 : before->second), text);
            }
            mach_port_deallocate(mach_task_self(), threads[i]);
        }
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof *threads);
        const double passed = now - threads_at_;
        const bool first = times_.empty();
        times_ = std::move(times);
        threads_at_ = now;
        if (first) return;
        std::sort(busiest.begin(), busiest.end(), std::greater<>());
        std::string line;
        for (size_t i = 0; i < std::min<size_t>(kThreads, busiest.size()); i++) {
            char text[128];
            snprintf(text, sizeof text, "%s%s %.0f %%", i ? ", " : "", busiest[i].second.c_str(), busiest[i].first * 100 / passed);
            line += text;
        }
        HeatLogDebug("profile", "threads (%u): %s", count, line.c_str());
    }

    const Watched watched_;
    FunctionStarts starts_;
    uintptr_t image_ = 0, end_ = 0;
    uint32_t samples_ = 0, busy_ = 0;
    std::unordered_map<uintptr_t, Count> counts_;   // by function
    std::unordered_map<uintptr_t, uintptr_t> system_; // functions of code elsewhere
    std::unordered_map<uint64_t, double> times_;
    double threads_at_ = 0;
};

} // namespace

// Not in the SDK's headers, only in its libraries (xnu, bsd/sys/resource_private.h).
extern "C" int thread_selfcounts(uint32_t kind, void *counts, size_t bytes);
extern "C" int proc_pid_rusage(int process, int kind, rusage_info_t *use);

void HeatLogCores(void) {
    struct Counts { // one for each kind of core, the fast ones first
        uint64_t instructions, cycles, user, system, nanojoules;
    };
    constexpr uint32_t kEachKindOfCore = 6;
    constexpr uint32_t kMost = 4;
    static thread_local Counts before[kMost]; // the thread's; the renderer of the next start is another
    static thread_local rusage_info_v6 app_before;
    static thread_local double at;
    static mach_timebase_info_data_t base;
    int32_t kinds = 0;
    size_t size = sizeof kinds;
    if (!base.denom) mach_timebase_info(&base);
    if (sysctlbyname("hw.nperflevels", &kinds, &size, nullptr, 0) || kinds < 1 || kinds > int32_t(kMost)) return;
    const auto seconds = [](uint64_t ticks) { return double(ticks) * base.numer / base.denom / 1e9; };
    const double now = Seconds(), passed = now - std::exchange(at, now);
    std::string line;
    char text[160];
    Counts counts[kMost] = {};
    if (thread_selfcounts(kEachKindOfCore, counts, size_t(kinds) * sizeof *counts)) {
        line = "not known";
    } else {
        for (int32_t i = 0; i < kinds; i++) {
            const Counts &a = before[i], &b = counts[i];
            const double worked = seconds(b.user + b.system - a.user - a.system), cycles = double(b.cycles - a.cycles);
            snprintf(text, sizeof text, "%s%.0f %% on %s cores at %.2f GHz with %.2f instructions a cycle, %.2f W", i ? "; " : "", worked * 100 / passed,
                     i ? "small" : "fast", worked > 0 ? cycles / worked / 1e9 : 0, cycles > 0 ? double(b.instructions - a.instructions) / cycles : 0,
                     double(b.nanojoules - a.nanojoules) / 1e9 / passed);
            line += text;
        }
    }
    memcpy(before, counts, sizeof before);
    rusage_info_v6 app = {};
    if (!proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t *>(&app))) {
        const rusage_info_v6 &a = app_before;
        const double all = seconds(app.ri_user_time + app.ri_system_time - a.ri_user_time - a.ri_system_time);
        const double fast = seconds(app.ri_user_ptime + app.ri_system_ptime - a.ri_user_ptime - a.ri_system_ptime);
        const double cycles = double(app.ri_cycles - a.ri_cycles), fast_cycles = double(app.ri_pcycles - a.ri_pcycles);
        snprintf(text, sizeof text, "; the app: %.0f %% on fast cores at %.2f GHz, %.0f %% on small ones at %.2f GHz, %.2f W", fast * 100 / passed,
                 fast > 0 ? fast_cycles / fast / 1e9 : 0, (all - fast) * 100 / passed, all > fast ? (cycles - fast_cycles) / (all - fast) / 1e9 : 0,
                 double(app.ri_energy_nj - a.ri_energy_nj) / 1e9 / passed);
        line += text;
        app_before = app;
    }
    static thread_local bool first = true; // since the app began: says little
    if (!std::exchange(first, false)) HeatLogDebug("cores", "the renderer: %s", line.c_str());
}

void HeatProfileThisThread(const char *name, int all) {
    if (!HeatLogIsDebug() || getenv("HEAT_NO_PROFILE")) return;
    const pthread_t self = pthread_self();
    const auto high = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(self));
    const Watched watched{mach_thread_self(), high - pthread_get_stacksize_np(self), high, name, all != 0};
    std::thread([watched] {
        pthread_setname_np("heat profiler");
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); // else it would never see a busy phone
        Profiler(watched).Loop();
    }).detach();
}
