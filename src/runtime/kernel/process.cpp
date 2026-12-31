#include "process.h"

#include "../core/call.h"
#include "../core/enter.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../host/stop.h"
#include "errors.h"
#include "modules.h"
#include "thread.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

namespace kernel {
namespace {

std::atomic<void (*)(int32_t)> at_end{nullptr};
uint64_t arguments; // of the game's main function, as its start code gets them
constexpr uint64_t kLongestStop = 5000000000;
std::atomic<uint64_t> heap_trace; // sceLibcHeapGetTraceInfo's place

const core::Reset reset([] { arguments = 0, heap_trace = 0; });

[[noreturn]] void End(int32_t status) {
    HeatLog("game", "the game ended itself with %d", status);
    if (const auto function = at_end.load()) {
        function(status);
        for (;;) host::Sleep(1000000000); // until Stop()
    }
    HeatLogFlush();
    std::_Exit(status);
}

[[noreturn]] void Run() {
    Thread *thread = Thread::Adopt("Main", 8 << 20);
    if (!thread) End(-1);
    Modules &modules = Modules::Get();
    modules.Start(modules.Find("libc"));

    static constexpr char kName[] = "/app0/eboot.bin";
    struct Arguments {
        int32_t count, reserved;
        uint64_t texts[33], entry;
        char name[32];
    };
    static_assert(offsetof(Arguments, entry) == 0x110);
    arguments = Memory::Get().Take(host::kPage, "arguments");
    auto *place = guest::At<Arguments>(arguments);
    memcpy(place->name, kName, sizeof kName);
    place->count = 1;
    place->texts[0] = arguments + offsetof(Arguments, name);
    place->entry = modules.At(game.entry);

    GuestContext &ctx = thread->ctx;
    ctx.rsp = (ctx.rsp & ~15ull) - 16; // the outermost frame: who walks up the stack stops at zeros
    memset(guest::At(ctx.rsp), 0, 16);
    ctx.rbp = ctx.rsp;
    ctx.rsp -= 16;
    guest::At<uint64_t>(ctx.rsp)[0] = 1;
    guest::At<uint64_t>(ctx.rsp)[1] = place->texts[0];
    ctx.rdi = arguments;
    ctx.rsi = 0;
    HeatLog("game", "version %s starts", game.title_version);
    EnterGuest(&ctx, modules.At(game.entry));
    End(int32_t(ctx.rax));
}

} // namespace

void OnEnd(void (*function)(int32_t status)) { at_end = function; }

void Prepare(const ProcessSetup &setup) {
    Memory::Get().Begin(setup.layout, game.image_bytes);
    Memory::Get().Configure(setup.direct_bytes, setup.flexible_bytes);
    Modules &modules = Modules::Get();
    modules.Begin(setup.layout.image);
    std::vector<ThreadVariables> variables;
    for (const GameVariables &v : game.variables) variables.push_back({modules.At(v.start), v.start_bytes, v.bytes, v.offset});
    SetThreadVariables(std::move(variables));
}

bool Start() {
    host::ThreadComes();
    if (host::StartThread("Main", 16 << 20, 700, [](void *) { Run(); }, nullptr)) return true;
    host::ThreadStaysAway();
    return false;
}

bool Stop() {
    if (!host::StopThreads(kLongestStop)) return false;
    HeatLog("game", "its threads are gone");
    return true;
}

void Reset() {
    core::Reset::All();
    Memory::Get().Reset();
    host::AllowThreads();
}

} // namespace kernel

using namespace kernel;

PS4(void, exit, int32_t status) { End(status); }
PS4(int32_t, getargc) { return arguments ? *guest::At<int32_t>(arguments) : 0; }
PS4(uint64_t, getargv) { return arguments ? arguments + 8 : 0; }
PS4(int32_t, getpid) { return 100; }
PS4(uint64_t, sceKernelGetProcParam) { return Modules::Get().At(game.parameters); }

PS4(void, __stack_chk_fail) {
    HeatLog("game", "a function of the game wrote past its stack frame");
    HeatLogFlush();
    std::abort();
}
static int32_t Raise(uint64_t error, uint64_t more) {
    if (more) return Sce(kInvalid);
    HeatLog("game", "the game reports error %#llx", (unsigned long long)error);
    if (error == 0xA0020007 || error == 0xA002000C || error == 0xA002000D) return 0; // goes on after these
    HeatLogFlush();
    std::abort();
}
PS4(int32_t, sceKernelDebugRaiseException, uint64_t error, uint64_t more) { return Raise(error, more); }
PS4(int32_t, sceKernelDebugRaiseExceptionOnReleaseMode, uint64_t error, uint64_t more) { return Raise(error, more); }

// A PS4 Slim that is not being debugged.
#define NOTHING(name) PS4(int32_t, name) { return 0; }
NOTHING(sceKernelIsNeoMode)
NOTHING(sceKernelIsAddressSanitizerEnabled)
NOTHING(sceKernelGetSanitizerMallocReplaceExternal)
NOTHING(sceKernelGetSanitizerNewReplaceExternal)
NOTHING(sceKernelPrintBacktraceWithModuleInfo)
NOTHING(__pthread_cxa_finalize)
NOTHING(_is_signal_return)
NOTHING(_sceKernelRtldSetApplicationHeapAPI) // our functions never use the game's heap
NOTHING(signal)
NOTHING(sigprocmask)
PS4(int32_t, sceKernelGetCpumode) { return 1; } // seven cores for the game
PS4(int32_t, __elf_phdr_match_addr, uint64_t, uint64_t address) { return address != 0; }

PS4(int32_t, sceLibcHeapGetTraceInfo, uint8_t *info) {
    if (uint64_t none = 0; !heap_trace)
        if (const uint64_t made = Memory::Get().Take(host::kPage, "heap trace"); !heap_trace.compare_exchange_strong(none, made)) Memory::Get().Give(made, host::kPage);
    const uint64_t place = heap_trace;
    if (!info) return 0;
    memset(info + 12, 0, 4);
    const uint64_t places[2] = {place, place + 16};
    memcpy(info + 16, places, sizeof places);
    return 0;
}

PS4(int32_t, sceRandomGetRandomNumber, void *to, uint64_t bytes) {
    if (!to || bytes > 64) return int32_t(0x817C0016);
    host::RandomBytes(to, bytes);
    return 0;
}

// The C library's own come from the game's libc.prx; these are the kernel's.
PS4(void *, memcpy, void *to, const void *from, uint64_t bytes) { return memmove(to, from, bytes); }
PS4_ALSO(memmove, memcpy)
PS4(void *, memset, void *to, int32_t value, uint64_t bytes) { return memset(to, value, bytes); }
PS4(int32_t, strcmp, const char *a, const char *b) { return strcmp(a, b); }
PS4(uint64_t, strlen, const char *text) { return strlen(text); }
PS4(char *, strcpy, char *to, const char *from) { return static_cast<char *>(memcpy(to, from, strlen(from) + 1)); }
PS4(char *, strncpy, char *to, const char *from, uint64_t most) {
    const uint64_t length = strnlen(from, most);
    memcpy(to, from, length);
    memset(to + length, 0, most - length);
    return to;
}
