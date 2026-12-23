# p-kernel x86 Makefile
# boot/x86 + kernel/common + arch/x86 を統合してQEMU起動イメージを生成

# ツールチェイン (上書き可: make CROSS=<prefix>-)
# i686 クロスがあればそれを使い、無ければネイティブ gcc -m32
# （CI は gcc-i686-linux-gnu を導入、ローカルは multilib で可）
ifneq ($(shell command -v i686-linux-gnu-gcc 2>/dev/null),)
CROSS ?= i686-linux-gnu-
else
CROSS ?=
endif
CC      = $(CROSS)gcc
AS      = $(CROSS)as
LD      = $(CROSS)ld

# ルートディレクトリ (このMakefileからの相対パス)
ROOT    = ../..
ARCH    = $(ROOT)/arch/x86
COMMON  = $(ROOT)/arch/common
# i18n manifesto: ark_profile.c #includes the GENERATED manifesto_page.h.
# Bare metal embeds ja+en ONLY (lean kernel, no web UI) — same as aarch64.
MANIFESTO_TXT  = $(COMMON)/web/manifesto.txt
MANIFESTO_PAGE = manifesto_page.h
ARCH_COMMON    = $(COMMON)
MANIFESTO_GEN  = $(ROOT)/tools/galaxy/gen_manifestos.py
include $(COMMON)/web/manifesto_langs.mk
MANIFESTO_SET  = $(MANIFESTO_LANGS_LEAN)
MTK3        = $(ROOT)/kernel/mtkernel3
MTK3_KNL    = $(MTK3)/kernel/tkernel
MTK3_SYSDEP = $(MTK3)/kernel/sysdepend/x86_pc
MTK3_LIBTM  = $(MTK3)/lib/libtm
INC_LIB = $(ROOT)/include/lib
INC_TOP = $(ROOT)/include

# インクルードパス
# arch/x86/include を先に置いてFM3依存ヘッダを上書き
# arch/common/include は分散層・AI層・kloader の共有ヘッダ
INCDIRS = \
    -I$(ARCH)/include \
    -I$(COMMON)/include \
    -I$(ROOT)/relay \
    -I$(MTK3)/kernel/knlinc \
    -I$(MTK3)/kernel/tkernel \
    -I$(MTK3)/include \
    -I$(MTK3)/include/tm \
    -I$(MTK3)/include/compat \
    -I$(MTK3)/config \
    -I$(INC_TOP) \
    -I$(INC_LIB)/libc \
    -I.

# コンパイルフラグ
# EXTRA_CFLAGS: appended last so callers can add defines without editing
# this file, e.g.  make EXTRA_CFLAGS=-DARK_BAREMETAL_SMOKE  (used by
# samples/31_ark_baremetal to build the bare-metal ARK smoke kernel).
EXTRA_CFLAGS ?=
# -ffp-contract=off: never fuse a*b+c into an FMA so the mind's float
#   math (dtr.c) rounds identically to every other target — "one mind,
#   one math" (guards the wave-49 salty-bug class; see `dtr fpdet`).
CFLAGS  = -Wall -Wextra -ffreestanding -fno-stack-protector -fno-pic \
          -fcf-protection=none -O1 -m32 -std=gnu11 \
          -ffp-contract=off -MMD -MP \
          -D_APP_X86_ -D_X86_PC_ \
          $(INCDIRS) $(EXTRA_CFLAGS)

LIBGCC  = $(shell $(CC) -m32 -print-libgcc-file-name)
LDFLAGS = -nostdlib -static -T linker.ld -m elf_i386

# -------------------------------------------------------------------
# boot/x86 ソース
# -------------------------------------------------------------------
BOOT_SRCS_C = main_mtk3.c idt.c memory.c pic.c timer.c
BOOT_SRCS_S = start.S isr.S
# 名前衝突する memory.o / timer.o は boot_ プレフィックス付きオブジェクトで区別
BOOT_OBJS   = main_mtk3.o idt.o boot_memory.o pic.o boot_timer.o start.o isr.o

# -------------------------------------------------------------------
# arch/x86 ソース (x86 固有: CPU/PIC/PIT/MMU/PIO/ドライバ実装)
# -------------------------------------------------------------------
ARCH_C_SRCS = \
    usermain.c \
    selftest.c \
    kserve.c \
    sio.c \
    vga.c \
    keyboard.c \
    shell.c \
    pci.c \
    rtl8139.c \
    arch_reboot.c \
    persist.c \
    blk_ssy.c \
    fs_ssy.c \
    ide.c \
    fat32.c \
    vfs.c \
    ark_bdev.c \
    net_ssy.c \
    gdt_user.c \
    syscall.c \
    user_obj.c \
    userspace.c \
    fpu.c \
    elf_loader.c \
    paging.c \
    sign_entropy.c

ARCH_OBJS = $(ARCH_C_SRCS:.c=.o)

# -------------------------------------------------------------------
# arch/common ソース (分散層・kloader: 全 arch 共通)
# -------------------------------------------------------------------
COMMON_C_SRCS = \
    tensor.c \
    ai_job.c \
    pipeline.c \
    ai_stats.c \
    netstack.c \
    drpc.c \
    swim.c \
    region.c \
    world.c \
    reflex.c \
    kdds.c \
    heal.c \
    guard.c \
    edf.c \
    replica.c \
    degrade.c \
    interocept.c \
    conscience.c \
    dmn.c \
    lm_consolidate.c \
    lm_self.c \
    self_access.c \
    ga.c \
    vital.c \
    gossip_learn.c \
    dtr.c \
    dtr_train.c \
    r3_incontext.c \
    r3_vocab.c \
    ark_profile.c \
    spec.c \
    retrieval.c \
    dkva.c \
    dproc.c \
    sfs.c \
    raft.c \
    spawn.c \
    moe.c \
    pmesh.c \
    kloader_task.c \
    mem_store.c \
    chat.c \
    demo_kdds.c \
    pfs_block.c \
    arkfs.c \
    lookup.c \
    placement.c \
    pfs_repl.c \
    pfs_dag.c \
    protect.c \
    genome.c \
    ed25519.c \
    sign.c \
    swarm_stop.c

# The contract suite (inbox #5, arch/common/tk_conform.c) is linked ONLY into
# -DPK_TKCONF test builds (tests/x86/run_tk_conform.sh), so the default
# bare-metal .text (the crown) is unchanged.
ifneq ($(findstring -DPK_TKCONF,$(EXTRA_CFLAGS)),)
COMMON_C_SRCS += tk_conform.c
endif
COMMON_OBJS = $(COMMON_C_SRCS:.c=.o)

# -------------------------------------------------------------------
# kernel/mtkernel3 ソース (μT-Kernel 3.0 コア)
# -------------------------------------------------------------------
MTK3_KNL_SRCS = \
    task.c \
    task_manage.c \
    task_sync.c \
    timer.c \
    time_calls.c \
    wait.c \
    semaphore.c \
    eventflag.c \
    mailbox.c \
    messagebuf.c \
    mutex.c \
    mempfix.c \
    mempool.c \
    memory.c \
    misc_calls.c \
    objname.c \
    rendezvous.c \
    klock.c \
    cpuctl.c \
    int.c \
    power.c \
    device.c \
    deviceio.c \
    tkinit.c \
    subsystem.c

MTK3_KNL_OBJS = $(MTK3_KNL_SRCS:.c=.o)

# 起動・初期タスク・標準ライブラリ・T-Monitor 互換ライブラリ
MTK3_MISC_OBJS = sysinit.o inittask.o tstdlib_string.o tstdlib_bitop.o \
                 libtm.o libtm_printf.o tm_com.o

# ターゲット依存部（x86 PC ベアメタルポート）
MTK3_SYSDEP_SRCS = cpu_cntl.c interrupt.c hw_setting.c devinit.c power_save.c
MTK3_SYSDEP_OBJS = $(MTK3_SYSDEP_SRCS:.c=.o) dispatch.o

KERNEL_OBJS = $(MTK3_KNL_OBJS) $(MTK3_MISC_OBJS) $(MTK3_SYSDEP_OBJS)

# -------------------------------------------------------------------
# lib/libc/string ソース (memset, strncpy など)
# -------------------------------------------------------------------
LIBSTR_DIR  = $(ROOT)/lib/libc/string
LIBSTR_SRCS = memset.c strncpy.c memcpy.c memmove.c memcmp.c strlen.c strcmp.c strncmp.c strcpy.c
LIBSTR_OBJS = $(LIBSTR_SRCS:.c=.o)

# -------------------------------------------------------------------
# relay/sha256.c — zero-dep SHA-256, needed by arch/common/pfs_block.c.
# Compiled with a libc-consistent include order (lib/libc stddef.h only;
# NOT include/stddef.h) so its <string.h>/<stddef.h> pair never mixes the
# two ptrdiff_t definitions. memcpy/memset/memcmp link from LIBSTR_OBJS.
# -------------------------------------------------------------------
RELAY_DIR    = $(ROOT)/relay
RELAY_OBJS   = sha256.o
RELAY_CFLAGS = -Wall -Wextra -ffreestanding -fno-stack-protector -fno-pic \
               -fcf-protection=none -O1 -m32 -std=gnu11 \
               -I$(RELAY_DIR) -I$(INC_LIB)/libc -I$(MTK3)/include/compat

# student_stub.o — WEAK no-op fallbacks for the resident-baby ABI
# (student_dmn_consolidate / student_dmn_heldout_loss / student_chat_generate).
# dmn.c references the first two; the real (strong) defs live in
# arch/common/llm/student_shell.c, which is HOSTED-ONLY (needs malloc/libm). On
# bare metal student_shell.c is not built, so these weak no-ops resolve the link.
STUDENT_STUB_OBJ = student_stub.o

ALL_OBJS = $(BOOT_OBJS) $(ARCH_OBJS) $(COMMON_OBJS) $(KERNEL_OBJS) $(LIBSTR_OBJS) $(RELAY_OBJS) $(STUDENT_STUB_OBJ)

TARGET = bootloader.bin

# -------------------------------------------------------------------
# kloader.bin — Stage-1 Kernel Loader (OS 依存なし, 0x50000 にロード)
# -------------------------------------------------------------------
KLOADER_SRCS_C = kl_main.c kl_fat32.c kl_net.c
KLOADER_SRCS_S = kloader_start.S
KLOADER_OBJS   = kl_main.o kl_fat32.o kl_net.o kloader_start.o

# kloader は OS ヘッダ不要 — インクルードパスなし
KLOADER_CFLAGS = -Wall -ffreestanding -fno-stack-protector -fno-pic \
                 -fcf-protection=none -O1 -m32 -std=gnu11 -I.

KLOADER_LDFLAGS = -nostdlib -static -T kloader.ld -m elf_i386

# 引数なしの make はカーネルまで作る（先頭のルールは kloader.bin）
.DEFAULT_GOAL := all

kloader.bin: $(KLOADER_OBJS)
	$(LD) $(KLOADER_LDFLAGS) -o $@ $^ $(LIBGCC)

kl_main.o:       kl_main.c;       $(CC) $(KLOADER_CFLAGS) -c $< -o $@
kl_fat32.o:      kl_fat32.c;      $(CC) $(KLOADER_CFLAGS) -c $< -o $@
kl_net.o:        kl_net.c;        $(CC) $(KLOADER_CFLAGS) -c $< -o $@
kloader_start.o: kloader_start.S; $(CC) $(KLOADER_CFLAGS) -c $< -o $@

# -------------------------------------------------------------------
# kernel.elf — カーネル本体 ELF (kloader がロードする)
# kernel.ld を使用: .multiboot を除去し _start を 0x100000 に配置
# -------------------------------------------------------------------
KERNEL_LDFLAGS = -nostdlib -static -T kernel.ld -m elf_i386

kernel.elf: $(ALL_OBJS)
	$(LD) $(KERNEL_LDFLAGS) -o $@ $^ $(LIBGCC)

# -------------------------------------------------------------------
# ビルドルール
# -------------------------------------------------------------------
all: $(TARGET) kloader.bin kernel.elf

$(TARGET): $(ALL_OBJS)
	$(LD) $(LDFLAGS) -o $@ $^ $(LIBGCC)

# boot/x86 C ソース (カレントディレクトリ) - 名前衝突回避のため個別ルール
main_mtk3.o:   main_mtk3.c;   $(CC) $(CFLAGS) -c $< -o $@
idt.o:         idt.c;         $(CC) $(CFLAGS) -c $< -o $@
boot_memory.o: memory.c;      $(CC) $(CFLAGS) -c $< -o $@
pic.o:         pic.c;         $(CC) $(CFLAGS) -c $< -o $@
boot_timer.o:  timer.c;       $(CC) $(CFLAGS) -c $< -o $@

# boot/x86 アセンブリ (カレントディレクトリ)
start.o: start.S; $(CC) $(CFLAGS) -c $< -o $@
isr.o:   isr.S;   $(CC) $(CFLAGS) -c $< -o $@

# arch/x86 C ソース
$(ARCH_C_SRCS:.c=.o): %.o: $(ARCH)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# arch/x86 アセンブリ
$(ARCH_S_SRCS:.S=.o): %.o: $(ARCH)/%.S
	$(CC) $(CFLAGS) -c $< -o $@

# i18n manifesto header generation (ark_profile.o is the only consumer
# on bare metal — galaxy.c is hosted-only).
$(MANIFESTO_PAGE): $(MANIFESTO_TXT) $(COMMON)/web/manifesto.en.txt $(MANIFESTO_GEN)
	python3 $(MANIFESTO_GEN) $@ $(MANIFESTO_SET)

ark_profile.o: $(MANIFESTO_PAGE)

# arch/common C ソース (分散層・kloader)
$(COMMON_OBJS): %.o: $(COMMON)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# arch/common/llm/student_stub.c — WEAK student-ABI fallbacks (see ALL_OBJS).
$(STUDENT_STUB_OBJ): %.o: $(COMMON)/llm/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# μT-Kernel 3.0 コア（sysinit の main() は knl_main() に改名）
MTK3_CFLAGS = $(CFLAGS) -DADD_PREFIX_KNL_TO_GLOBAL_NAME

$(MTK3_KNL_OBJS): %.o: $(MTK3_KNL)/%.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

sysinit.o: $(MTK3)/kernel/sysinit/sysinit.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

inittask.o: $(MTK3)/kernel/inittask/inittask.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

tstdlib_string.o: $(MTK3)/kernel/tstdlib/string.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

tstdlib_bitop.o: $(MTK3)/kernel/tstdlib/bitop.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

libtm.o: $(MTK3_LIBTM)/libtm.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

libtm_printf.o: $(MTK3_LIBTM)/libtm_printf.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

tm_com.o: $(MTK3_LIBTM)/sysdepend/x86_pc/tm_com.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

$(MTK3_SYSDEP_SRCS:.c=.o): %.o: $(MTK3_SYSDEP)/%.c
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

dispatch.o: $(MTK3_SYSDEP)/dispatch.S
	$(CC) $(MTK3_CFLAGS) -c $< -o $@

# lib/libc/string C ソース
$(LIBSTR_OBJS): %.o: $(LIBSTR_DIR)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# relay/sha256.c — 専用 CFLAGS (上の RELAY_CFLAGS コメント参照)
$(RELAY_OBJS): %.o: $(RELAY_DIR)/%.c
	$(CC) $(RELAY_CFLAGS) -c $< -o $@

# -------------------------------------------------------------------
# 実行ターゲット
# -------------------------------------------------------------------
NETDEV  = -netdev user,id=n0 -device rtl8139,netdev=n0
# 256 MB: Linux ELFs load at 0x08048000 which is above the 128 MB default
QEMU_MEM = -m 256

# Distributed two-node setup (QEMU UDP multicast = virtual Ethernet hub)
# Run in two separate terminals: make run-node0, then make run-node1
# Both use the same multicast group — no listen/connect asymmetry needed.
MCAST     = 230.0.0.1:1234
NODEDEV0  = -netdev socket,id=n0,mcast=$(MCAST) \
            -device rtl8139,netdev=n0,mac=52:54:00:00:00:01
NODEDEV1  = -netdev socket,id=n0,mcast=$(MCAST) \
            -device rtl8139,netdev=n0,mac=52:54:00:00:00:02
NODEDEV2  = -netdev socket,id=n0,mcast=$(MCAST) \
            -device rtl8139,netdev=n0,mac=52:54:00:00:00:03

# -------------------------------------------------------------------
# ディスクイメージ (FAT32, ATA PIO経由でVFSからマウント)
# -------------------------------------------------------------------
DISK_IMG = disk.img
DISK_SIZE_MB = 32
USERLAND_X86 = ../../userland/x86

# FAT32ディスクイメージ作成
# mkdosfs / mformat が必要 (dosfstools パッケージ)
$(DISK_IMG): $(TARGET) kernel.elf
	dd if=/dev/zero of=$@ bs=1M count=$(DISK_SIZE_MB)
	mkdosfs -F 32 -n "PKERNEL" $@
	$(CROSS)objcopy -O binary $(TARGET) pknl.raw
	mcopy -i $@ pknl.raw ::PKNL.BIN
	mcopy -i $@ kernel.elf ::KERNEL.ELF
	$(MAKE) -C $(USERLAND_X86) CROSS=$(CROSS)
	mcopy -i $@ $(USERLAND_X86)/01_posix/01_hello/hello.elf         ::hello.elf
	mcopy -i $@ $(USERLAND_X86)/01_posix/02_posix_io/posix_io.elf   ::posix_io.elf
	mcopy -i $@ $(USERLAND_X86)/01_posix/03_stdin_echo/stdin_echo.elf   ::stdin_echo.elf
	mcopy -i $@ $(USERLAND_X86)/01_posix/04_readdir/readdir.elf         ::readdir.elf
	mcopy -i $@ $(USERLAND_X86)/01_posix/05_posix2/posix2.elf           ::posix2.elf
	mcopy -i $@ $(USERLAND_X86)/01_posix/06_kdds/kdds_demo.elf          ::kdds_demo.elf
	mcopy -i $@ $(USERLAND_X86)/02_rtos/01_rtos_task/rtos_task.elf ::rtos_task.elf
	mcopy -i $@ $(USERLAND_X86)/02_rtos/02_rtos_sync/rtos_sync.elf ::rtos_sync.elf
	mcopy -i $@ $(USERLAND_X86)/02_rtos/03_mutex/mutex.elf             ::mutex.elf
	mcopy -i $@ $(USERLAND_X86)/02_rtos/04_task_ext/task_ext.elf      ::task_ext.elf
	mcopy -i $@ $(USERLAND_X86)/03_ipc/01_mailbox/mailbox.elf         ::mailbox.elf
	mcopy -i $@ $(USERLAND_X86)/03_ipc/02_msgbuf/msgbuf.elf           ::msgbuf.elf
	mcopy -i $@ $(USERLAND_X86)/03_ipc/03_rendezvous/rendezvous.elf  ::rendezvous.elf
	mcopy -i $@ $(USERLAND_X86)/04_memory/01_mempool/mempool.elf         ::mempool.elf
	mcopy -i $@ $(USERLAND_X86)/05_time/01_time/time.elf               ::time.elf
	mcopy -i $@ $(USERLAND_X86)/05_time/02_cyc_alm/cyc_alm.elf        ::cyc_alm.elf
	mcopy -i $@ $(USERLAND_X86)/06_system/01_ref/ref.elf                 ::ref.elf
	mcopy -i $@ $(USERLAND_X86)/06_system/02_misc/misc.elf               ::misc.elf
	mcopy -i $@ $(USERLAND_X86)/07_network/01_net_infer/net_infer.elf      ::net_infer.elf
	mcopy -i $@ $(USERLAND_X86)/07_network/02_http_get/http_get.elf       ::http_get.elf
	mcopy -i $@ $(USERLAND_X86)/07_network/03_multicast/multicast.elf     ::multicast.elf
	mcopy -i $@ $(USERLAND_X86)/07_network/04_edf_infer/edf_infer.elf     ::edf_infer.elf
	mcopy -i $@ $(USERLAND_X86)/08_system/01_kloader_d/kloader_d.elf      ::kloader_d.elf
	mcopy -i $@ $(USERLAND_X86)/09_ai/01_infer_d/infer_d.elf             ::infer_d.elf
	mcopy -i $@ $(USERLAND_X86)/11_ai/01_persist_demo/persist_demo.elf   ::persist_demo.elf
	mcopy -i $@ $(USERLAND_X86)/11_ai/02_cluster_stat/cluster_stat.elf   ::cluster_stat.elf
	mcopy -i $@ $(USERLAND_X86)/12_ring3/01_core_moe/core_moe.elf       ::core_moe.elf
	mcopy -i $@ $(USERLAND_X86)/12_ring3/02_core_crash/core_crash.elf   ::core_crash.elf
	mcopy -i $@ $(USERLAND_X86)/12_ring3/03_core_mind/core_mind.elf     ::core_mind.elf
	mmd   -i $@ ::etc 2>/dev/null || true
	mcopy -i $@ ../../samples/08_system/init.rc                            ::etc/init.rc

disk: $(DISK_IMG)

run: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 $(NETDEV)

run-headless: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none $(NETDEV)

run-disk: $(TARGET) $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0

# ディスク + ネットワーク (RTL8139 QEMU user-net 10.0.2.0/24)
# TCP/UDP サンプル (18_http_get, 17_net_infer) を動かす場合に使用
run-disk-net: $(TARGET) $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0 $(NETDEV)

# -------------------------------------------------------------------
# ARK bare-metal smoke test (samples/31_ark_baremetal)
# Build the kernel with the ARK_BAREMETAL_SMOKE driver in boot/x86/main.c,
# attach a RAW disk (NOT FAT32 — ARK lays down its own superblock), and run.
# The driver formats/writes/syncs, remounts off the physical device, and
# sha256-verifies the read-back. Re-running on the same image proves
# cross-reboot durability. Driven by samples/31_ark_baremetal/run.sh.
# -------------------------------------------------------------------
ARK_DISK_IMG  = ark_disk.img
ARK_DISK_MB   = 8

$(ARK_DISK_IMG):
	dd if=/dev/zero of=$@ bs=1M count=$(ARK_DISK_MB)

# Force a clean rebuild with the smoke define, then run with the raw disk.
ark-smoke-build:
	$(MAKE) clean
	$(MAKE) EXTRA_CFLAGS=-DARK_BAREMETAL_SMOKE $(TARGET)

run-ark-smoke: ark-smoke-build $(ARK_DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 \
	    -display none -no-reboot \
	    -drive file=$(ARK_DISK_IMG),format=raw,if=ide,index=0

run-nonet: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none

run-log: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial file:serial.log -cpu qemu64 $(NETDEV)

debug: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -s -S -cpu qemu64 $(NETDEV)

# デバッグシンボル付きビルド (gdb用)
TARGET_ELF = bootloader.elf
debug-build: CFLAGS += -g3 -O0
debug-build: LDFLAGS_ELF = -nostdlib -static -T linker.ld -m elf_i386
debug-build: $(ALL_OBJS)
	$(LD) $(LDFLAGS_ELF) -o $(TARGET_ELF) $^ $(LIBGCC)
	$(LD) $(LDFLAGS) -o $(TARGET) $^ $(LIBGCC)
	@echo "[OK] debug build: $(TARGET_ELF) + $(TARGET)"

# GDBアタッチ (別ターミナルで make debug 後に実行)
gdb: $(TARGET_ELF)
	gdb-multiarch -x .gdbinit $(TARGET_ELF)

# シンボルなしでも接続だけする場合
gdb-bare:
	gdb-multiarch -ex "set architecture i386:x86-64" \
	              -ex "target remote localhost:1234"

# ソロ Raft モード: user-net (インターネット到達可) + node 0 MAC
# → drpc/raft が初期化され、単体でもリーダー選出が動作する
SOLODEV = -netdev user,id=n0 -device rtl8139,netdev=n0,mac=52:54:00:00:00:01

run-solo: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none $(SOLODEV)

run-solo-disk: $(TARGET) $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 -display none \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0 $(SOLODEV)

run-node0: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 $(NODEDEV0)

run-node1: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 $(NODEDEV1)

run-node2: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 $(NODEDEV2)

# ディスク付き2ノードクラスタ (disk.img を事前にビルドしておくこと)
run-node0-disk: $(TARGET) $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0 $(NODEDEV0)

run-node1-disk: $(TARGET) $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel $(TARGET) -serial stdio -cpu qemu64 \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0 $(NODEDEV1)

# -------------------------------------------------------------------
# kloader ベースの実行ターゲット
# kloader.bin (0x50000) → FAT32ディスク上の PKNL.BIN (0x100000) を起動
# -------------------------------------------------------------------
# ネットブート: kloader.bin だけ持つ新規ノード（ディスクなし）
# 別ターミナルで run-kloader-node0 を起動しておくとカーネルを受け取れる
KLOADER_BOOT_MAC = 52:54:00:00:00:10
run-kloader-boot: kloader.bin
	qemu-system-x86_64 $(QEMU_MEM) -kernel kloader.bin \
	    -serial stdio -cpu qemu64 \
	    -netdev socket,id=n0,mcast=$(MCAST) \
	    -device rtl8139,netdev=n0,mac=$(KLOADER_BOOT_MAC)

run-kloader: kloader.bin $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_MEM) -kernel kloader.bin -serial stdio -cpu qemu64 -display none \
	    -drive file=$(DISK_IMG),format=raw,if=ide,index=0

# 3ノードクラスタ kloader 版
# 事前に: cp disk.img node0.img && cp disk.img node1.img && cp disk.img node2.img
run-kloader-node0: kloader.bin node0.img
	qemu-system-x86_64 $(QEMU_MEM) -kernel kloader.bin -serial stdio -cpu qemu64 \
	    -drive file=node0.img,format=raw,if=ide,index=0 $(NODEDEV0)

run-kloader-node1: kloader.bin node1.img
	qemu-system-x86_64 $(QEMU_MEM) -kernel kloader.bin -serial stdio -cpu qemu64 \
	    -drive file=node1.img,format=raw,if=ide,index=0 $(NODEDEV1)

run-kloader-node2: kloader.bin node2.img
	qemu-system-x86_64 $(QEMU_MEM) -kernel kloader.bin -serial stdio -cpu qemu64 \
	    -drive file=node2.img,format=raw,if=ide,index=0 $(NODEDEV2)

# 旧来の単体テスト用ターゲット (boot/x86のみ)
run-32: $(TARGET)
	qemu-system-i386 -kernel $(TARGET) -serial stdio -display none

run-boot: $(TARGET)
	qemu-system-x86_64 $(QEMU_MEM) -drive format=raw,file=$(TARGET) -serial stdio -cpu qemu64 -display none

clean:
	rm -f $(ALL_OBJS) $(TARGET) $(KLOADER_OBJS) kloader.bin kernel.elf serial.log
	$(MAKE) -C $(USERLAND_X86) clean 2>/dev/null || true

clean-disk:
	rm -f $(DISK_IMG) $(ARK_DISK_IMG)

.PHONY: all clean clean-disk disk run run-disk run-disk-net run-log debug run-32 run-boot \
        run-solo run-solo-disk \
        run-node0 run-node1 run-node2 run-node0-disk run-node1-disk \
        run-kloader run-kloader-boot \
        run-kloader-node0 run-kloader-node1 run-kloader-node2 \
        ark-smoke-build run-ark-smoke \
        debug-build gdb gdb-bare
-include $(wildcard *.d)
