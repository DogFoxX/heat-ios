// The way into the translated game (iOS), and what its code needs of the runtime. The registers and
// the bridge itself are in the translation's trampoline_arm64.s; the names here are the ones it calls.
#include "translated/recomp_runtime.h"

#include "../host/host.h"
#include "../host/stop.h"
#include "../kernel/game.h"
#include "../kernel/modules.h"
#include "call.h"
#include "enter.h"
#include "hook.h"
#include "log.h"
#include "reset.h"

#include <algorithm>
#include <arm_neon.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

// --- Which code belongs to an address -----------------------------------------------------------
// The bridge looks functions up by the address's bits 32-47, 16-31 and 4-15. An entry of the last
// table is the function there or, with bit 0 set, a table of 16 more for the bits 0-3.

using Function = recomp_fn_t;
extern "C" {
Function **g_dispatch_l1[1 << 16];
void recomp_enter_guest(GuestContext *ctx, Function function);
void recomp_guest_setjmp();
}

namespace {

constexpr uintptr_t kMore = 1;

template <class T> T *Table(size_t entries) {
    auto *table = static_cast<T *>(calloc(entries, sizeof(T)));
    if (!table) abort();
    return table;
}

Function Find(uint64_t address) {
    if (address >> 48) return nullptr;
    Function **second = g_dispatch_l1[address >> 32];
    Function *third = second ? second[address >> 16 & 0xFFFF] : nullptr;
    if (!third) return nullptr;
    const auto entry = reinterpret_cast<uintptr_t>(third[address >> 4 & 0xFFF]);
    if (entry & kMore) return reinterpret_cast<Function *>(entry - kMore)[address & 15];
    return address & 15 ? nullptr : reinterpret_cast<Function>(entry);
}

std::vector<RecompResumePoint> resume_points;

[[noreturn]] void Stop() {
    HeatLogFlush();
    abort(); // the crash report has the registers
}

} // namespace

// All of this happens before the game runs.
extern "C" void recomp_register_fn(uint64_t address, Function function) {
    if (address >> 48) return;
    Function **&second = g_dispatch_l1[address >> 32];
    if (!second) second = Table<Function *>(1 << 16);
    Function *&third = second[address >> 16 & 0xFFFF];
    if (!third) third = Table<Function>(1 << 12);
    Function &place = third[address >> 4 & 0xFFF];
    const auto entry = reinterpret_cast<uintptr_t>(place);
    if (entry & kMore) {
        reinterpret_cast<Function *>(entry - kMore)[address & 15] = function;
    } else if (address & 15) {
        auto *more = Table<Function>(16);
        more[0] = place;
        more[address & 15] = function;
        place = reinterpret_cast<Function>(reinterpret_cast<uintptr_t>(more) + kMore);
    } else {
        place = function;
    }
}

extern "C" void recomp_register_resume_points(const RecompResumePoint *points) {
    for (; points->guest; points++) resume_points.push_back(*points);
}

// Functions of ours for the game's tables. Their addresses are behind the image, where nothing else is.
struct Hook {
    void (*function)(GuestContext *);
    uint64_t address;
};
extern "C" Hook heat_hooks[8];
Hook heat_hooks[8];
extern "C" const char heat_hook_entries[];

static size_t hooks_made = 0;
static const core::Reset reset([] { hooks_made = 0; });

uint64_t MakeCallable(void (*function)(GuestContext *)) {
    size_t &made = hooks_made;
    if (made == std::size(heat_hooks)) return 0;
    const uint64_t address = kernel::Modules::Get().At((kernel::game.image_bytes + 0xFFFF) & ~0xFFFFull) + made * 16;
    heat_hooks[made] = {function, address};
    recomp_register_fn(address, reinterpret_cast<Function>(uintptr_t(heat_hook_entries + made * 16)));
    made++;
    return address;
}

extern "C" const char heat_guest_text_start[], heat_guest_text_end[];

void PrepareTranslated() {
    if (!resume_points.empty()) return; // the game is started again: nothing of this has changed
    host::SetGameCode(uint64_t(heat_guest_text_start), uint64_t(heat_guest_text_end));
    recomp_init_dispatch_table();
    // Where the same place was translated with several functions, the one it lies in counts: the last
    // that starts before it.
    std::sort(resume_points.begin(), resume_points.end(), [](const RecompResumePoint &a, const RecompResumePoint &b) {
        if (a.guest != b.guest) return a.guest < b.guest;
        const bool in_a = a.fn <= a.guest, in_b = b.fn <= b.guest;
        return in_a != in_b ? in_a : a.fn > b.fn;
    });
    const auto same = [](const RecompResumePoint &a, const RecompResumePoint &b) { return a.guest == b.guest; };
    resume_points.erase(std::unique(resume_points.begin(), resume_points.end(), same), resume_points.end());
    // setjmp must keep the host's stack too, so the bridge has its own.
    const kernel::Modules &modules = kernel::Modules::Get();
    for (const char *name : {"setjmp", "_setjmp", "sigsetjmp"})
        if (const uint64_t address = modules.Symbol(modules.Find("libc"), name)) recomp_register_fn(address, reinterpret_cast<Function>(recomp_guest_setjmp));
    HeatLogDebug("game", "%zu places to go on after an exception", resume_points.size());
}

void EnterGuest(GuestContext *ctx, uint64_t address) {
    const Function function = Find(address);
    if (!function) {
        HeatLog("game", "there is no code at %#llx to call", address);
        Stop();
    }
    ctx->rsp -= 8;
    *guest::At<uint64_t>(ctx->rsp) = 0;
    recomp_enter_guest(ctx, function);
}

// The game jumps or calls where the table has nothing.
extern "C" void recomp_dispatch_external(GuestContext *ctx, uint64_t address) {
    HeatLog("game", "jumps to %#llx, which is no code; from %#llx", address, ctx ? *guest::At<uint64_t>(ctx->rsp) : 0);
    Stop();
}

extern "C" void recomp_unsupported_instruction(uint64_t address, uint64_t function, const char *instruction) {
    HeatLog("game", "%#llx (in %#llx) is not translated: %s", address, function, instruction ? instruction : "?");
    Stop();
}

extern "C" void recomp_unimplemented_shim(GuestContext *ctx, const char *name) {
    HeatLog("game", "calls %s, which we don't have, from %#llx", name + strlen("shim_"), *guest::At<uint64_t>(ctx->rsp));
    ctx->rax = 0;
    ctx->rsp += 8;
}

// --- Jumps out of functions ---------------------------------------------------------------------

namespace {

struct Jump { // as the bridge writes it
    uint64_t buffer; // the game's jmp_buf
    uintptr_t host[3];
    uint64_t guest[8];
};
struct Target {
    uintptr_t code, stack;
};
thread_local std::vector<Jump> jumps;

} // namespace

extern "C" {
void recomp_guest_do_longjmp(GuestContext *ctx, const Jump *to, int32_t value);

void recomp_save_jmp_record(GuestContext *, const Jump *jump) {
    constexpr size_t kMost = 64;
    std::erase_if(jumps, [&](const Jump &old) { return old.buffer == jump->buffer; });
    if (jumps.size() == kMost) jumps.erase(jumps.begin());
    jumps.push_back(*jump);
}

void shim_guest_nonlocal_jump(GuestContext *ctx) {
    const auto found = std::find_if(jumps.rbegin(), jumps.rend(), [&](const Jump &jump) { return jump.buffer == ctx->rdi; });
    if (found == jumps.rend()) {
        HeatLog("game", "longjmp to %#llx, where no setjmp was", ctx->rdi);
        Stop();
    }
    const Jump to = *found;
    jumps.resize(size_t(jumps.rend() - found)); // it stays: the game may come back again
    recomp_guest_do_longjmp(ctx, &to, int32_t(ctx->rsi));
}

// The game returned with a stack pointer that is not its function's: an exception was thrown, and the
// code that catches it is further up. Each running function of the game has {return address, stack
// pointer at its start} on the host's stack, the innermost first.
Target recomp_resolve_nonlocal_ret(GuestContext *ctx, uintptr_t first, uintptr_t end, uint64_t address) {
    uint64_t before = 0;
    for (uintptr_t frame = first; frame + 16 <= end; frame += 16) {
        const uint64_t start = reinterpret_cast<const uint64_t *>(frame)[1];
        if (start < before) break;
        before = start;
        if (start < ctx->rsp) continue;
        const auto point = std::lower_bound(resume_points.begin(), resume_points.end(), address, [](const RecompResumePoint &p, uint64_t a) { return p.guest < a; });
        if (point == resume_points.end() || point->guest != address) break;
        return {point->host, frame};
    }
    ctx->rip = address;
    HeatLog("game", "returns to %#llx with stack pointer %#llx, where nothing can go on", address, ctx->rsp);
    Stop();
}

// --- Waiting in a loop --------------------------------------------------------------------------
// The PAUSE instruction: a thread waits for another one and tries again and again. After some tries
// it sleeps for a moment, which costs the phone less.

// Called with the game's registers in the vector registers: it must not touch those.
__attribute__((target("general-regs-only"))) bool recomp_spin_pause_impl(GuestContext *ctx) {
    constexpr uint32_t kTries = 64;
    if (++ctx->pauses < kTries) return false;
    ctx->pauses = 0;
    return true;
}
void recomp_spin_pause_sleep() { host::Sleep(20000); }

} // extern "C"

// --- Instructions that take a function ----------------------------------------------------------

namespace {

// PCMPISTRI and PCMPESTRI ("Processing of Strings" in Intel's manual): compares two texts of bytes or
// words in one of four ways and gives the first or last place that fits. `a` is the first operand,
// `b` the one whose places count.
template <class T> struct Texts {
    static constexpr int kCount = 16 / sizeof(T);
    T a[kCount], b[kCount];
    int a_length, b_length;

    Texts(const void *first, const void *second) {
        memcpy(a, first, 16);
        memcpy(b, second, 16);
    }
    static int Length(const T *text) { return int(std::find(text, text + kCount, T(0)) - text); }

    bool Fits(int way, int place) const {
        switch (way) {
        case 0: // is one of a's
            return place < b_length && std::find(a, a + a_length, b[place]) != a + a_length;
        case 1: // is in one of a's ranges
            for (int i = 0; place < b_length && i + 1 < a_length; i += 2)
                if (b[place] >= a[i] && b[place] <= a[i + 1]) return true;
            return false;
        case 2: // is the same in a
            return place < a_length && place < b_length ? a[place] == b[place] : place >= a_length && place >= b_length;
        default: // a starts there, as far as can be seen
            for (int i = 0; i < a_length && place + i < kCount; i++)
                if (place + i >= b_length || a[i] != b[place + i]) return false;
            return true;
        }
    }

    void Run(GuestContext *ctx, uint8_t mode) const {
        uint32_t fits = 0;
        for (int i = 0; i < kCount; i++) fits |= uint32_t(Fits(mode >> 2 & 3, i)) << i;
        if (mode & 0x10) fits ^= mode & 0x20 ? (1u << b_length) - 1 : (1u << kCount) - 1;
        ctx->rcx = uint64_t(!fits ? kCount : mode & 0x40 ? 31 - __builtin_clz(fits) : __builtin_ctz(fits));
        ctx->flags[GuestContext::kCarry] = fits != 0;
        ctx->flags[GuestContext::kParity] = ctx->flags[GuestContext::kAdjust] = 0;
        ctx->flags[GuestContext::kZero] = b_length < kCount;
        ctx->flags[GuestContext::kSign] = a_length < kCount;
        ctx->flags[GuestContext::kOverflow] = fits & 1;
    }
};

template <class Do> void WithTexts(const void *a, const void *b, uint8_t mode, Do run) {
    switch (mode & 3) {
    case 0: return run(Texts<uint8_t>(a, b));
    case 1: return run(Texts<uint16_t>(a, b));
    case 2: return run(Texts<int8_t>(a, b));
    default: return run(Texts<int16_t>(a, b));
    }
}

// cos(a) for 0 <= a < 2^63. The x87 takes away multiples of half of pi with pi rounded to 66 bits, and
// what is left of that error is in its results. So a and pi are integers here: a * 2^65 and pi * 2^64.
double Cosine(double a) {
    constexpr unsigned __int128 kPi = (unsigned __int128)3 << 64 | 0x243F6A8885A308D3;
    if (a < 0.5) return std::cos(a);
    int exponent;
    const auto digits = uint64_t(std::ldexp(std::frexp(a, &exponent), 53));
    const unsigned __int128 whole = (unsigned __int128)digits << (exponent + 12);
    const auto quarter = uint64_t(whole / kPi);
    auto rest = __int128(whole % kPi);
    const bool next = (unsigned __int128)rest > kPi / 2;
    if (next) rest -= kPi;
    const double much = double(rest), little = std::ldexp(double(rest - __int128(much)), -65), angle = std::ldexp(much, -65);
    const double sine = std::sin(angle), cosine = std::cos(angle);
    const bool odd = (quarter + next) & 1, turned = (quarter + next + 1) & 2;
    const double result = odd ? std::fma(cosine, little, sine) : std::fma(-sine, little, cosine);
    return turned ? -result : result;
}

} // namespace

extern "C" {

void recomp_vpcmpistri_impl(GuestContext *ctx, const void *b, const void *a, uint8_t mode) {
    WithTexts(a, b, mode, [&](auto texts) {
        texts.a_length = texts.Length(texts.a), texts.b_length = texts.Length(texts.b);
        texts.Run(ctx, mode);
    });
}

void recomp_vpcmpe_stri_impl(GuestContext *ctx, const void *b, const void *a, uint8_t mode) {
    const auto length = [](uint64_t given, int most) { return int(std::min<int64_t>(std::llabs(int32_t(given)), most)); };
    WithTexts(a, b, mode, [&](auto texts) {
        texts.a_length = length(ctx->rax, texts.kCount), texts.b_length = length(ctx->rdx, texts.kCount);
        texts.Run(ctx, mode);
    });
}

struct Words {
    uint64_t low, high; // returned in x0 and x1
};
Words recomp_vaeskeygenassist_impl(Words from, uint8_t round) {
    // The chip's instruction also moves bytes between the columns, which shows nothing if all are the same.
    const auto substitute = [](uint32_t word) { return vgetq_lane_u32(vreinterpretq_u32_u8(vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(word)), vdupq_n_u8(0))), 0); };
    const auto pair = [&](uint64_t half) {
        const uint32_t word = substitute(uint32_t(half >> 32));
        return uint64_t((word >> 8 | word << 24) ^ round) << 32 | word;
    };
    return {pair(from.low), pair(from.high)};
}

void recomp_x87_fcos_impl(GuestContext *ctx) {
    double &top = ctx->x87[ctx->x87_top & 7];
    ctx->x87_status &= uint16_t(~0x0600); // C1 and C2
    if (std::isnan(top)) top = std::copysign(__builtin_nan(""), top);
    else if (std::isinf(top)) top = -__builtin_nan("");
    else if (std::fabs(top) >= 0x1p63) ctx->x87_status |= 0x0400; // C2: too large, stays as it is
    else top = Cosine(std::fabs(top));
}

// --- For the crash report (crash.c) -------------------------------------------------------------

const GuestContext *HeatGameContext() { return guest::Context(); }

bool HeatIsGameCode(uint64_t address) {
    for (const kernel::GameModule &module : kernel::game.modules)
        for (const auto &segment : module.segments)
            if (segment.protection & 1 && !(segment.protection & 2) && address - segment.place < segment.bytes) return true;
    return false;
}

} // extern "C"
