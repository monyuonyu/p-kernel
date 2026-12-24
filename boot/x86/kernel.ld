/* kernel.ld — p-kernel ELF linker script (loaded by kloader)
 *
 * Differs from linker.ld:
 *  - .multiboot section is discarded (kloader has its own Multiboot header)
 *  - .text.start comes first so _start lands exactly at 0x100000
 *
 * kloader jumps to e_entry (= _start = 0x100000) after loading all PT_LOAD
 * segments.  EAX/EBX contain the original Multiboot magic/info pointer so
 * start.S proceeds identically to a direct Multiboot boot.
 */
ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

SECTIONS {
    . = 0x100000;

    .text : {
        *(.text.start)
        *(.text)
    }

    .rodata : {
        *(.rodata)
    }

    .data : {
        *(.data)
    }

    /* ロードイメージはここまで（kloader_task.c が送るのもこの手前まで） */
    __image_end = .;
    ASSERT(__image_end <= 0x400000, "kernel image reaches the user region (0x400000)")

    /* 0x400000-0xFFFFFF はリング3のプログラムのもの（paging.c の領域 A）。
     * カーネルの変数とその後ろのヒープ (_kernel_end から) はその上に置く。
     * [__bss_start, __bss_end) は start.S がゼロクリアする */
    . = 0x1000000;
    __bss_start = .;
    .bss : {
        *(COMMON)
        *(.bss)
    }
    __bss_end = .;

    .noinit (NOLOAD) : {
        *(.noinit)
    }

    _kernel_end = ALIGN(4096);

    /DISCARD/ : {
        *(.comment)
        *(.multiboot)
    }
}
