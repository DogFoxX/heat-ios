// PS4 functions as plain C++ functions:
//
//   PS4(int32_t, sceKernelClose, int32_t file) { ... }
//
// defines what the translated code calls (shim_sceKernelClose). Arguments and the result travel as
// the System V ABI has them. A pointer argument arrives as a pointer into the game's memory (null
// stays null); a guest address that is only passed on is a uint64_t. A GuestContext * argument is the
// caller's context and takes no register.
#pragma once
#include "../guest.h"

#include <initializer_list>
#include <tuple>
#include <type_traits>
#include <utility>

namespace guest {

extern uint8_t *memory; // where guest address 0 is; null on Windows, where addresses are the same

// Calculated as numbers: a pointer that starts at null may not be moved.
template <class T = uint8_t> T *At(uint64_t address) { return address ? reinterpret_cast<T *>(uint64_t(memory) + address) : nullptr; }
inline uint64_t Address(const void *place) { return place ? uint64_t(place) - uint64_t(memory) : 0; }

// The calling thread's.
GuestContext *Context();

// Calls a function of the game on the calling guest thread and gives back its rax. xmm0 to xmm7 are
// taken from and left in the context.
uint64_t Call(uint64_t function, std::initializer_list<uint64_t> arguments = {});

namespace detail {

struct Reader {
    GuestContext *ctx;
    int integers = 0, floats = 0, stack = 0;

    uint64_t Integer() {
        const uint64_t registers[] = {ctx->rdi, ctx->rsi, ctx->rdx, ctx->rcx, ctx->r8, ctx->r9};
        return integers < 6 ? registers[integers++] : *At<uint64_t>(ctx->rsp + 8 + 8 * uint64_t(stack++));
    }
    template <class T> T Next() {
        if constexpr (std::is_same_v<T, GuestContext *>) return ctx;
        else if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(At(Integer()));
        else if constexpr (std::is_same_v<T, float>) return ctx->xmm[floats++][0];
        else if constexpr (std::is_same_v<T, double>) return *reinterpret_cast<double *>(ctx->xmm[floats++]);
        else return T(Integer());
    }
};

template <class R, class... A> void Invoke(GuestContext *ctx, R (*function)(A...)) {
    Reader reader{ctx};
    std::tuple<A...> arguments{reader.Next<A>()...}; // braces: in order
    if constexpr (std::is_void_v<R>) {
        std::apply(function, arguments);
    } else {
        const R result = std::apply(function, arguments);
        if constexpr (std::is_pointer_v<R>) ctx->rax = Address(result);
        else if constexpr (std::is_same_v<R, float>) ctx->xmm[0][0] = result;
        else if constexpr (std::is_same_v<R, double>) *reinterpret_cast<double *>(ctx->xmm[0]) = result;
        else ctx->rax = uint64_t(int64_t(result));
    }
    ctx->rsp += 8;
}

} // namespace detail
} // namespace guest

#define PS4(Result, name, ...)                                                                                         \
    static Result name##_(__VA_ARGS__);                                                                                \
    extern "C" void shim_##name(GuestContext *ctx) { guest::detail::Invoke(ctx, name##_); }                            \
    static Result name##_(__VA_ARGS__)

// Another name for the same function.
#define PS4_ALSO(name, of)                                                                                             \
    extern "C" void shim_##name(GuestContext *ctx) { shim_##of(ctx); }
