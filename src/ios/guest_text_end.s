// Marks the end of the game's code; tools/build_guest.py links it behind the last translated file.
.section __TEXT,__recomp_guest,regular,pure_instructions
.p2align 2
.globl _heat_guest_text_end
.no_dead_strip _heat_guest_text_end
_heat_guest_text_end:
    brk #1
