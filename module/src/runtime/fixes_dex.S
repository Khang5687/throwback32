// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The compiled ../fixes/java (java_fixes.h). TB32_FIXES_DEX is its path in the build folder.
    .section .rodata.tb32_fixes_dex,"a",%progbits
    .balign 8
    .globl tb32_fixes_dex
    .hidden tb32_fixes_dex
tb32_fixes_dex:
    .incbin TB32_FIXES_DEX
    .globl tb32_fixes_dex_end
    .hidden tb32_fixes_dex_end
tb32_fixes_dex_end:
    .section .note.GNU-stack,"",%progbits
