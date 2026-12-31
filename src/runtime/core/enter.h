// The way into the game's code, for each kind of code: translated.cpp (iOS) and the test host's
// native.cpp (the original x86-64 on Windows).
#pragma once
#include "../guest.h"

// Runs the game's function at the address with the context's registers until it returns; they are
// then in the context. rsp must be a multiple of 16; a return address is put below it.
void EnterGuest(GuestContext *ctx, uint64_t address);

// iOS only, once before the game starts and after kernel::Prepare(): finds all of the translated code.
void PrepareTranslated();
