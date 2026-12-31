// What the C files that the translation makes (out/translated/dispatch.c and code_*_reg.c) include:
// how they tell the runtime where each function of the game is. translated.cpp has the other side.
#pragma once
#include "../../guest.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*recomp_fn_t)(GuestContext *);

// A place in the middle of a function where the game's code can go on: what catches an exception.
typedef struct RecompResumePoint {
    uint64_t guest, fn; // its address and that of its function
    uintptr_t host;     // its translated code
} RecompResumePoint;

void recomp_init_dispatch_table(void); // dispatch.c: calls the next two for all there is
void recomp_register_fn(uint64_t address, recomp_fn_t function);
void recomp_register_resume_points(const RecompResumePoint *points); // the last one has address 0

// A PS4 function that exists, but that the game does not call as far as is known.
void recomp_unimplemented_shim(GuestContext *ctx, const char *name);
// An instruction that the translator does not know.
void recomp_unsupported_instruction(uint64_t address, uint64_t function, const char *instruction);

#ifdef __cplusplus
}
#endif
