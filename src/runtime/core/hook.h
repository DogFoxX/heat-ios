// Functions of ours that the game calls like its own, for methods in its tables (translated.cpp on iOS,
// native.cpp in the test host).
#pragma once
#include "../guest.h"

// An address the game can call; 0: there are no more (a few are enough). Only before the game runs.
// `function` takes what a PS4 function does (call.h: guest::detail::Invoke).
uint64_t MakeCallable(void (*function)(GuestContext *ctx));
