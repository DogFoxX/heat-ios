// The entries behind MakeCallable: each goes on to the bridge (trampoline_arm64.s) with the function in
// x0 and the address the game called in x1, as the translation's own entries for PS4 functions do.
.section __TEXT,__recomp_guest,regular,pure_instructions
.p2align 2
.macro ENTRY number
    adrp x0, _heat_hooks@PAGE
    add  x0, x0, _heat_hooks@PAGEOFF
    ldp  x0, x1, [x0, #16 * \number]
    b    _recomp_call_shim
.endm
.globl _heat_hook_entries
_heat_hook_entries:
    ENTRY 0
    ENTRY 1
    ENTRY 2
    ENTRY 3
    ENTRY 4
    ENTRY 5
    ENTRY 6
    ENTRY 7
