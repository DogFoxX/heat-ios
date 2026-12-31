// What the translated game and the runtime agree on. This is all of PS4Recomp that our runtime may
// rely on: the registers as the translated code stores them before it calls a PS4 function.
#pragma once
#include <assert.h>
#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GuestContext {
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, fs_base, gs_base;
    enum { kCarry, kZero, kSign, kOverflow, kParity, kAdjust, kDirection };
    uint8_t flags[7];
    alignas(16) float xmm[16][4], ymm_high[16][4];
    double x87[8];
    int32_t x87_top;
    uint16_t x87_control, x87_status;
    uint32_t mxcsr;
    uint64_t mmx[8];
    uint8_t *memory;       // host address of guest address 0
    uint64_t memory_bytes; // of address space
    uint32_t pauses;       // PAUSE instructions since the thread last slept for them (translated.cpp)
} GuestContext;
static_assert(offsetof(GuestContext, rip) == 0x80, "trampoline_arm64.s");
static_assert(offsetof(GuestContext, fs_base) == 0x88, "trampoline_arm64.s");
static_assert(offsetof(GuestContext, xmm) == 0xa0, "trampoline_arm64.s");
static_assert(offsetof(GuestContext, mxcsr) == 0x2e8, "trampoline_arm64.s");
static_assert(offsetof(GuestContext, memory) == 0x330, "trampoline_arm64.s");
static_assert(offsetof(GuestContext, memory_bytes) == 0x338, "the translated code checks addresses with it");

// A PS4 function the game calls. Its arguments are in rdi, rsi, rdx, rcx, r8, r9 and xmm0-7.
#define PS4_FUNCTION(name) void shim_##name(GuestContext *ctx); void shim_##name(GuestContext *ctx)

// Host pointer to guest memory; NULL stays NULL.
static inline void *GuestPointer(const GuestContext *ctx, uint64_t address) {
    return address ? ctx->memory + address : NULL;
}

// Leaves a PS4 function: the result, and the return address taken off the guest's stack.
static inline void GuestReturn(GuestContext *ctx, int64_t result) {
    ctx->rax = (uint64_t)result;
    ctx->rsp += 8;
}
