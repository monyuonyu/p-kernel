# 完全64ビット移行カーネル（段階的アーキテクチャ）
.code32

# Multiboot ヘッダー
.set MULTIBOOT_MAGIC, 0x1BADB002
.set MULTIBOOT_FLAGS, 0x00000006    # メモリマップ情報を要求
.set MULTIBOOT_CHECKSUM, -(MULTIBOOT_MAGIC + MULTIBOOT_FLAGS)

.section .text.start,"ax"
.global _start

# エントリポイント — kloader は 0x100000 へジャンプ、QEMU は ELF エントリポイントを使用
# どちらも最終的に _start_real へ到達する
_start:
    jmp _start_real         # kloader 対応: マルチブートヘッダーをスキップ

.align 4
multiboot_header:           # QEMU Multiboot スキャン用 (8KB 以内に配置)
    .long MULTIBOOT_MAGIC
    .long MULTIBOOT_FLAGS
    .long MULTIBOOT_CHECKSUM

_start_real:
    cli                 # 割り込み無効化

    # .bss をゼロクリア（EAX/EBX は Multiboot 情報なので壊さない）。
    # QEMU -kernel は ELF を読むときに済ませてくれるが、kloader が読む
    # 生イメージには .bss が無く、再起動後の RAM には前回の値が残る。
    cld
    mov %eax, %edx
    mov $__bss_start, %edi
    mov $__bss_end, %ecx
    sub %edi, %ecx
    xor %eax, %eax
    rep stosb
    mov %edx, %eax

    # Multiboot情報を保存（64ビット移行前）
    # EAX = マジック番号, EBX = Multiboot情報構造体のアドレス
    mov %eax, multiboot_magic
    mov %ebx, multiboot_info_ptr
    
    # スタック設定（32ビット）
    # 専用領域: 固定番地 0x200000 は大きくなった .bss の中で、変数を壊していた
    mov $boot_stack_top, %esp
    
    # 32ビットシリアルポート初期化
    call serial_init_32
    
    # 32ビット開始メッセージ
    pushl $starting_msg
    call print_string_32
    addl $4, %esp
    
    # 64ビットロングモード対応チェック
    call check_long_mode_support
    test %eax, %eax
    jz no_long_mode_error
    
    # 64ビット移行開始メッセージ
    pushl $entering_64_msg
    call print_string_32
    addl $4, %esp
    
    # 64ビットロングモードに移行
    call enter_long_mode
    
no_long_mode_error:
    pushl $no_64bit_error_msg
    call print_string_32
    addl $4, %esp
    jmp hang_32

# 64ビットロングモード対応チェック
check_long_mode_support:
    # CPUID機能の存在確認
    pushfl
    pop %eax
    mov %eax, %ecx
    xor $0x200000, %eax  # ID ビットを反転
    push %eax
    popfl
    pushfl
    pop %eax
    xor %ecx, %eax
    jz no_cpuid_support
    
    # 拡張CPUID機能確認
    mov $0x80000000, %eax
    cpuid
    cmp $0x80000001, %eax
    jb no_long_mode_support
    
    # ロングモード対応確認
    mov $0x80000001, %eax
    cpuid
    test $0x20000000, %edx  # LM ビット
    jz no_long_mode_support
    
    mov $1, %eax
    ret

no_cpuid_support:
no_long_mode_support:
    mov $0, %eax
    ret

# 64ビットロングモードに移行
enter_long_mode:
    # PAE有効化
    mov %cr4, %eax
    or $0x20, %eax      # PAE ビット
    mov %eax, %cr4
    
    # ページテーブル設定
    call setup_page_tables
    
    # ページテーブルをCR3に設定
    mov $pml4_table, %eax
    mov %eax, %cr3
    
    # IA32_EFER MSRでロングモード有効化
    mov $0xC0000080, %ecx  # IA32_EFER MSR
    rdmsr
    or $0x100, %eax        # LME ビット
    wrmsr
    
    # ページング有効化（ロングモード移行）
    mov %cr0, %eax
    or $0x80000000, %eax   # PG ビット
    mov %eax, %cr0
    
    # 64ビットGDTをロード
    lgdt gdt64_descriptor
    
    # 64ビットモードへ移行（32ビット互換モードで継続）
    ljmp $0x08, $compat_mode_64

# 64ビット互換モードでの実行（32ビットコードとして実行）
compat_mode_64:
    # セグメントレジスタ設定
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    
    # 成功メッセージ
    pushl $success_64_msg
    call print_string_32
    addl $4, %esp
    
    # 32ビットCコードを呼び出し（64ビット環境で実行）
    call main
    
    jmp hang_32

# ページテーブル設定（アイデンティティマッピング）
setup_page_tables:
    # すべてのページテーブルをクリア
    mov $pml4_table, %edi
    mov $0, %eax
    mov $3072, %ecx  # 3 * 4096 / 4
    rep stosl
    
    # PML4テーブル（最上位）
    # US=1 (0x04) を設定: ring3がすべてのページにアクセス可能にする
    mov $pml4_table, %edi
    mov $pdp_table, %eax
    or $0x07, %eax      # Present + Writable + User/Supervisor
    mov %eax, (%edi)

    # PDPテーブル
    mov $pdp_table, %edi
    mov $pd_table, %eax
    or $0x07, %eax      # Present + Writable + User/Supervisor
    mov %eax, (%edi)

    # PDテーブル（2MBページ使用）
    # US=1 を設定: ring3ユーザーコードがすべての2MBページにアクセス可能
    mov $pd_table, %edi
    mov $0, %eax
pd_loop:
    mov %eax, %ebx
    shl $21, %ebx       # 2MBページ
    or $0x87, %ebx      # Present + Writable + Page Size + User/Supervisor
    mov %ebx, (%edi)
    add $8, %edi
    inc %eax
    cmp $512, %eax
    jl pd_loop
    
    ret

# 32ビットシリアルポート初期化
serial_init_32:
    push %eax
    push %edx
    
    mov $0x3f8, %dx     # COM1ポート
    inc %dx
    mov $0x00, %al
    out %al, %dx        # 割り込み無効
    
    mov $0x3f8, %dx
    add $3, %dx
    mov $0x80, %al
    out %al, %dx        # DLAB有効
    
    mov $0x3f8, %dx
    mov $0x03, %al
    out %al, %dx        # 分周器下位
    
    inc %dx
    mov $0x00, %al
    out %al, %dx        # 分周器上位
    
    add $2, %dx
    mov $0x03, %al
    out %al, %dx        # 8ビット、パリティなし
    
    inc %dx
    mov $0xc7, %al
    out %al, %dx        # FIFO有効
    
    pop %edx
    pop %eax
    ret

# 32ビット文字列出力
print_string_32:
    push %ebp
    mov %esp, %ebp
    push %esi
    push %eax
    
    mov 8(%ebp), %esi
print_loop_32:
    lodsb
    test %al, %al
    jz print_done_32
    call serial_putc_32
    jmp print_loop_32
print_done_32:
    pop %eax
    pop %esi
    pop %ebp
    ret

# 32ビットシリアル出力
serial_putc_32:
    push %eax
    push %edx
    
    mov %al, %ah      # 文字をAHに保存
    mov $0x3f8, %dx
    add $5, %dx
wait_tx_32:
    in %dx, %al
    test $0x20, %al
    jz wait_tx_32
    mov $0x3f8, %dx
    mov %ah, %al      # 保存した文字をALに復帰
    out %al, %dx
    
    pop %edx
    pop %eax
    ret

hang_32:
    jmp hang_32

# メッセージ定義
.section .rodata
starting_msg:
    .asciz "Starting 32-bit kernel with 64-bit long mode capability...\r\n"

entering_64_msg:
    .asciz "Entering 64-bit long mode transition...\r\n"

success_64_msg:
    .asciz "64-bit long mode successfully activated! Running in compatibility mode.\r\n"

no_64bit_error_msg:
    .asciz "ERROR: 64-bit long mode not supported on this CPU!\r\n"

# 64ビット用GDT
.section .data
.align 8
gdt64_start:
    .quad 0                         # [0] NULL                        (selector 0x00)
    .quad 0x00cf9a000000ffff        # [1] 32ビット互換コード (ring0)   (selector 0x08)
    .quad 0x00cf92000000ffff        # [2] 32ビット互換データ (ring0)   (selector 0x10)
    .quad 0x00af9a000000ffff        # [3] 64ビットコード    (ring0)   (selector 0x18, L=1,D=0)
    .quad 0                         # [4] ring3コード  — gdt_user.c で設定 (selector 0x20)
    .quad 0                         # [5] ring3データ  — gdt_user.c で設定 (selector 0x28)
    .quad 0                         # [6] 64-bit TSS lo — gdt_user.c で設定 (selector 0x30)
    .quad 0                         # [7] 64-bit TSS hi — gdt_user.c で設定
    .quad 0                         # [8] ユーザー TLS — gdt_user.c で設定 (selector 0x40)
gdt64_end:

gdt64_descriptor:
    .word gdt64_end - gdt64_start - 1
    .long gdt64_start

# ページテーブル（4KB境界でアライン）
.section .bss
.align 4096
pml4_table:
    .space 4096

.align 4096
pdp_table:
    .space 4096

.align 4096
pd_table:
    .space 4096

# ブート用スタック（初期タスクが始まるまで使う）
.align 16
boot_stack:
    .space 16384
boot_stack_top:

# Multiboot情報保存用変数
.section .data
.global multiboot_magic
.global multiboot_info_ptr
multiboot_magic:
    .long 0

multiboot_info_ptr:
    .long 0