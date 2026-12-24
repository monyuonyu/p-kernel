/*
 *  user.ld — linker script for p-kernel user-mode ELF32 programs
 *
 *  Code is placed at USER_CODE_BASE = 0x00400000 (4 MB).
 *  Every program is linked to the same addresses; the kernel maps them to
 *  memory of its own for each one (arch/x86/paging.c).
 */

OUTPUT_FORMAT(elf32-i386)
OUTPUT_ARCH(i386)
ENTRY(_start)

SECTIONS
{
    . = 0x00400000;

    .text   : { *(.text*)   }
    .rodata : { *(.rodata*) }
    .data   : { *(.data*)   }
    .bss    : { *(COMMON) *(.bss*) }

    /* Strip metadata that inflates the binary */
    /DISCARD/ : {
        *(.note*)
        *(.eh_frame*)
        *(.comment*)
        *(.gnu*)
    }
}
