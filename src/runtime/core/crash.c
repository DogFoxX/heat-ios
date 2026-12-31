#include "crash.h"

#include "../guest.h"
#include "log.h"
#include "session.h"

#include <dlfcn.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>
#include <time.h>

extern const struct mach_header_64 __dso_handle; // the start of the app in memory
extern const char heat_guest_text_start[], heat_guest_text_end[]; // the translated game's code
// translated.cpp: this thread's registers as last stored (NULL: not one of the game's), and whether an
// address is in the code of the game or one of its modules.
extern const GuestContext *HeatGameContext(void);
extern bool HeatIsGameCode(uint64_t address);

enum { kMostCalls = 24, kStackWords = 512 };

static bool Copy(uint64_t from, void *to, size_t bytes) {
    vm_size_t copied = 0;
    return vm_read_overwrite(mach_task_self(), from, bytes, (vm_address_t)to, &copied) == KERN_SUCCESS && copied == bytes;
}

static void Place(uint64_t address, char *out, size_t room) {
    Dl_info from;
    const uint64_t app = (uint64_t)&__dso_handle;
    if (!address || !dladdr((void *)address, &from)) {
        snprintf(out, room, "0x%llx", address);
    } else if ((uint64_t)from.dli_fbase == app) {
        snprintf(out, room, "Heat 0x%llx", address - app + 0x100000000);
    } else {
        const char *name = strrchr(from.dli_fname, '/');
        snprintf(out, room, "%s+0x%llx", name ? name + 1 : from.dli_fname, address - (uint64_t)from.dli_fbase);
    }
}

static void Calls(uint64_t pc, uint64_t lr, uint64_t frame) {
    char place[128];
    Place(pc, place, sizeof place);
    HeatLogCrash("[crash] at %s", place);
    Place(lr, place, sizeof place);
    HeatLogCrash("[crash]   from %s", place);
    for (int i = 0; i < kMostCalls; i++) {
        uint64_t next[2];
        if (!frame || frame & 7 || !Copy(frame, next, sizeof next) || next[0] <= frame) break;
        Place(next[1], place, sizeof place);
        HeatLogCrash("[crash]   from %s", place);
        frame = next[0];
    }
}

static void GuestCalls(const GuestContext *game, uint64_t rsp) {
    static uint64_t stack[kStackWords];
    if (rsp >= game->memory_bytes - sizeof stack) return;
    int shown = 0;
    // One page at a time: the stack may end before all of it.
    for (size_t at = 0; at < kStackWords && shown < kMostCalls; at += 128) {
        if (!Copy((uint64_t)game->memory + rsp + at * 8, stack + at, 128 * 8)) break;
        for (size_t i = at; i < at + 128 && shown < kMostCalls; i++) {
            if (!HeatIsGameCode(stack[i])) continue;
            HeatLogCrash("[crash]   stack +0x%zx: game 0x%llx", i * 8, stack[i]);
            shown++;
        }
    }
}

// What the game's registers point to: often the object that was damaged.
static void Behind(const GuestContext *game, const uint64_t registers[16]) {
    static const char *const kNames[16] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
                                           "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
    for (int i = 0; i < 16; i++) {
        const uint64_t address = registers[i];
        uint64_t words[8];
        if (address < 0x10000 || address >= game->memory_bytes - sizeof words) continue;
        if (!Copy((uint64_t)game->memory + address, words, sizeof words)) continue;
        HeatLogCrash("[crash]   at %s: %llx %llx %llx %llx %llx %llx %llx %llx", kNames[i], words[0], words[1], words[2], words[3],
                     words[4], words[5], words[6], words[7]);
    }
}

static void Guest(const uint64_t *x, uint64_t pc) {
    const GuestContext *game = HeatGameContext();
    if (!game) return;
    if (pc >= (uint64_t)heat_guest_text_start && pc < (uint64_t)heat_guest_text_end) {
        // The translated code keeps the game's registers in these.
        HeatLogCrash("[crash] in the game's code: rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx",
                     x[19], x[20], x[21], x[22], x[23], x[24], x[25], x[26]);
        HeatLogCrash("[crash]   r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx fs %llx", x[8],
                     x[9], x[10], x[11], x[12], x[13], x[14], x[15], x[27]);
        const uint64_t registers[16] = {x[19], x[20], x[21], x[22], x[23], x[24], x[25], x[26], x[8], x[9], x[10], x[11], x[12], x[13], x[14], x[15]};
        GuestCalls(game, x[26]);
        Behind(game, registers);
    } else {
        HeatLogCrash("[crash] the game called: rip %llx rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx",
                     game->rip, game->rax, game->rbx, game->rcx, game->rdx, game->rsi, game->rdi, game->rbp, game->rsp);
        HeatLogCrash("[crash]   r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx", game->r8,
                     game->r9, game->r10, game->r11, game->r12, game->r13, game->r14, game->r15);
        const uint64_t registers[16] = {game->rax, game->rbx, game->rcx, game->rdx, game->rsi, game->rdi, game->rbp, game->rsp,
                                        game->r8, game->r9, game->r10, game->r11, game->r12, game->r13, game->r14, game->r15};
        GuestCalls(game, game->rsp);
        Behind(game, registers);
    }
    HeatLogCrash("[crash] the game's memory starts at %p", (void *)game->memory);
}

static const int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT, SIGSYS};

static void Report(int signal_number, siginfo_t *info, void *context) {
    // Only the first: what follows is mostly its result. The game's jobs run on several threads at once, and
    // so crash at once: the others wait here, or iOS would end the app before the report is written. A fault
    // of this handler itself ends the app, as the signal is held back meanwhile.
    static atomic_flag reported = ATOMIC_FLAG_INIT;
    static atomic_bool written;
    if (atomic_flag_test_and_set(&reported)) {
        for (int i = 0; i < 300 && !atomic_load(&written); i++) nanosleep(&(struct timespec){0, 10000000}, NULL);
    } else {
        const arm_thread_state64_t *state = &((ucontext_t *)context)->uc_mcontext->__ss;
        const uint64_t address = (uint64_t)info->si_addr;
        char name[64] = "";
        pthread_getname_np(pthread_self(), name, sizeof name);
        // What Metal or a library printed about it is still on its way through output.c.
        if (signal_number == SIGABRT) nanosleep(&(struct timespec){0, 100000000}, NULL);
        HeatLogCrashBegin();
        HeatLogCrash("[crash] %s, address 0x%llx, thread \"%s\"", strsignal(signal_number), address, name);
        const GuestContext *game = HeatGameContext();
        if (game && address >= (uint64_t)game->memory && address - (uint64_t)game->memory < game->memory_bytes)
            HeatLogCrash("[crash] that is the game's address 0x%llx", address - (uint64_t)game->memory);
        Calls(state->__pc, state->__lr, state->__fp);
        Guest(state->__x, state->__pc);
        for (int i = 0; i < 28; i += 7)
            HeatLogCrash("[crash] x%d: %llx %llx %llx %llx %llx %llx %llx", i, state->__x[i], state->__x[i + 1],
                         state->__x[i + 2], state->__x[i + 3], state->__x[i + 4], state->__x[i + 5], state->__x[i + 6]);
        const HeatSession *session = HeatSessionNow();
        HeatLogCrash("[crash] x28 %llx sp %llx; after %.0f s and %llu frames, memory used %u MiB, left %u MiB",
                     state->__x[28], state->__sp, session->seconds, session->frames, session->used, session->left);
        HeatSessionNow()->state = kSessionCrashed;
        for (size_t i = 0; i < sizeof kSignals / sizeof *kSignals; i++) signal(kSignals[i], SIG_DFL);
        atomic_store(&written, true);
    }
    // On return the same instruction faults again, or abort() goes on, and the app ends as iOS expects.
}

void HeatReportCrashes(void) {
    struct sigaction action = {.sa_sigaction = Report, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigemptyset(&action.sa_mask);
    for (size_t i = 0; i < sizeof kSignals / sizeof *kSignals; i++) sigaction(kSignals[i], &action, NULL);
}
