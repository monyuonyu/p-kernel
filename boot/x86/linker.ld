/* QEMU 完全64ビットカーネル用リンカースクリプト */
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

    /* ロードイメージはここまで（kloader_task.c が送るのもこの手前まで）。
     * [__bss_start, __bss_end) は start.S がゼロクリアする */
    __bss_start = .;
    .bss : {
        *(COMMON)
        *(.bss)
    }
    __bss_end = .;

    .noinit (NOLOAD) : {
        *(.noinit)
    }

    _kernel_end = ALIGN(4096);  /* ページ境界に丸めたカーネル終端アドレス */

    /DISCARD/ : {
        *(.comment)
    }
}
