// What iOS lets the app use before it closes it, in MiB: what it had used when this was first asked for, and what
// was left then. 6 GiB on an iPhone 17 with Increased Memory Limit, 3.3 without.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif
int HeatMemoryLimit(void);
#ifdef __cplusplus
}
#endif
