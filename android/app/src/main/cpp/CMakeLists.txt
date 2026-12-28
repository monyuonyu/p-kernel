# android/app/src/main/cpp/CMakeLists.txt
#
# Builds libpkernel.so by reusing the arch/linux/aarch64 + arch/common
# + kernel/mtkernel3 (uT-Kernel 3.0) sources via relative paths. Drop into an Android
# Studio project that's configured for CMake; the rest of the gradle
# files (build.gradle, AndroidManifest.xml) live alongside.
#
# Toolchain assumption: ndk-bundle r25c or newer, API 21+, only the
# arm64-v8a ABI for now (x86_64 sibling arrives with the x86 port).

cmake_minimum_required(VERSION 3.18)
project(pkernel LANGUAGES C ASM)

# From this file at android/app/src/main/cpp/CMakeLists.txt, climb 5 dirs
# to reach the p-kernel source root (cpp → main → src → app → android → root).
# Phase A's original 6-level path was off-by-one; it accidentally worked
# only because Phase A used boot/linux/Makefile (the host .so target) for
# its dlopen smoke test instead of the NDK build below.
set(PK_ROOT  ${CMAKE_SOURCE_DIR}/../../../../..)
set(ARCH_LX  ${PK_ROOT}/arch/linux)
set(ARCH_AA  ${PK_ROOT}/arch/aarch64)
set(ARCH_CO  ${PK_ROOT}/arch/common)
set(MTK3     ${PK_ROOT}/kernel/mtkernel3)
set(MTK3_KNL ${MTK3}/kernel/tkernel)
set(MTK3_SD  ${MTK3}/kernel/sysdepend/linux_aarch64)
set(MTK3_TM  ${MTK3}/lib/libtm)
set(INC_TOP  ${PK_ROOT}/include)
set(INC_LIB  ${PK_ROOT}/include/lib)
set(LIBSTR   ${PK_ROOT}/lib/libc/string)
set(RELAY    ${PK_ROOT}/relay)

# Headers — same path order as boot/linux/Makefile.
# arch/linux/include sits BEFORE arch/aarch64/include so the hosted
# utk_config_depend.h (CFN_REALMEMEND = ~0UL, required for PIE/ASLR-safe
# Imalloc init) wins over the bare-metal one (0x50000000UL).
#
# μT-Kernel 3.0 コアは Bionic のヘッダ（stdint/stddef）をそのまま使う
# （boot/linux/Makefile と同じ方針。2.0 時代のプレースホルダ libc
#  -idirafter は廃止）。
include_directories(
    ${ARCH_LX}/aarch64/include
    ${ARCH_LX}/include
    ${ARCH_AA}/include
    ${ARCH_CO}/include/lp64
    ${ARCH_CO}/include
    ${RELAY}
    ${MTK3}/kernel/knlinc
    ${MTK3}/kernel/tkernel
    ${MTK3}/include
    ${MTK3}/include/tm
    ${MTK3}/include/compat
    ${MTK3}/config
)

add_compile_definitions(_APP_AARCH64_ _APP_LINUX_ _TK_HOSTED_LIBC_ _LINUX_AARCH64_)
# Android 15+ 16KB page size: NDK r26 links 4KB-aligned LOAD segments by
# default; newer devices (and Play policy) require 16KB ELF alignment.
add_link_options(-Wl,-z,max-page-size=16384)
# Disable Bionic's FORTIFY headers: they include <limits.h> expecting
# POSIX-complete contents (SSIZE_MAX, etc.), but our T-Kernel placeholder
# include/kernel/tkernel/limits.h is on the include path FIRST and only
# defines the C-standard subset. The host glibc build doesn't trigger
# this because glibc defaults FORTIFY off; NDK clang on Bionic defaults
# it on. Re-arming our own bounds checks lives in the kernel, not libc.
add_compile_options(-Wall -Wextra -O1 -ffp-contract=off -fPIC -fvisibility=hidden
                    -fno-stack-protector -fno-common -std=gnu11
                    -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)
# -fvisibility=hidden: only the JNI bridge's JNIEXPORT'd symbols and the
# pkernel_main entry (visibility("default") in main.c) are externally
# visible. Cuts ld errors about "may bind externally" on cpu_support.S's
# adrp + add :lo12: against arch_irq_disabled_flag / knl_ctxtsk / etc.

# boot/linux/main.c is renamed via -Dmain=pkernel_main below so the
# JNI's own main symbol is unaffected.
set(BOOT     ${PK_ROOT}/boot/linux/main_mtk3.c)
set_source_files_properties(${BOOT} PROPERTIES
    COMPILE_DEFINITIONS "main=pkernel_main")

# Per-arch (arch/linux/aarch64)
set(ARCH_SRC
    ${ARCH_LX}/aarch64/usermain.c
    ${ARCH_LX}/aarch64/sio.c
    ${ARCH_LX}/aarch64/pci.c
    ${ARCH_LX}/aarch64/rtl8139.c
    ${ARCH_LX}/aarch64/net_unix.c
    ${ARCH_LX}/aarch64/net_relay.c
    ${ARCH_LX}/aarch64/net_relay_tcp.c
    ${ARCH_LX}/aarch64/net_lan.c
    ${ARCH_LX}/aarch64/net_dispatch.c
    ${ARCH_LX}/aarch64/supernode_autopromote.c
    ${ARCH_LX}/aarch64/galaxy_posix.c
    ${ARCH_LX}/aarch64/arch_reboot.c
    ${ARCH_LX}/aarch64/vfs_stub.c
    ${ARCH_LX}/aarch64/preempt.c
    ${ARCH_LX}/aarch64/fault.c
    ${ARCH_LX}/aarch64/time.c
)

# arch/linux (cross-arch hosted) shared sources — same list as
# boot/linux/Makefile's ARCH_SHARED_C_SRCS. selfc/pfs_durable/pfs_ark are
# needed by the now-included p-fs + ARK profile stack (galaxy /self.json,
# ark-profile manifesto consent). sign_entropy.c is the hosted entropy
# source (/dev/urandom; Bionic-compatible) that arch/common/sign.c +
# ed25519.c draw node-key randomness from (Ed25519 signing, wave-38).
set(ARCH_SHARED_SRC
    ${ARCH_LX}/selfc.c
    ${ARCH_LX}/selfc_proc.c
    ${ARCH_LX}/pfs_durable.c
    ${ARCH_LX}/console_ring.c
    ${ARCH_LX}/pfs_ark.c
    ${ARCH_LX}/sign_entropy.c
    # N-0: per-install stable/distinct default node id (used by net_lan /
    # net_relay / galaxy when PKERNEL_NODE_ID is unset). Lock-stepped with
    # boot/linux/Makefile's ARCH_SHARED_C_SRCS.
    ${ARCH_LX}/node_id.c
    # N2c: the node key and the incarnation kept across restarts.
    ${ARCH_LX}/node_ident.c
    # `tkconf pool` / `tkconf nosw`: the shared-state probes for the exit
    # dispatch (pk_nosw.h), on every hosted target.
    ${ARCH_LX}/pool_preempt.c
)

# relay-side sha256 — same canonical source as boot/linux/Makefile.
# net_relay.c calls into hmac_sha256 to authenticate v2 wire packets.
set(RELAY_SRC
    ${RELAY}/sha256.c
)

# arch/common (AI + distributed). EXPLICIT list, matching
# boot/linux/Makefile's COMMON_C_SRCS. Earlier this used file(GLOB *.c)
# but that hauled in driver-host files that the hosted port doesn't
# need (and that pull in T-Kernel-only error constants).
#
# Lock-step is enforced by tools/android/check_parity.sh (run it after
# touching EITHER this list or boot/linux/Makefile). r3_vocab.c (LM-8 real
# words), ed25519.c + sign.c (wave-38 Ed25519 manifest signing) are the
# wave-37..45 additions. sign.c references selfc ONLY in comments (no
# tcc_/selfc_ calls), so it links on Bionic with selfc itself absent.
set(COMMON_SRC
    ${ARCH_CO}/tensor.c
    ${ARCH_CO}/ai_job.c
    ${ARCH_CO}/pipeline.c
    ${ARCH_CO}/ai_stats.c
    ${ARCH_CO}/netstack.c
    ${ARCH_CO}/drpc.c
    ${ARCH_CO}/swim.c
    ${ARCH_CO}/region.c
    ${ARCH_CO}/world.c
    ${ARCH_CO}/reflex.c
    ${ARCH_CO}/kdds.c
    ${ARCH_CO}/replica.c
    ${ARCH_CO}/pmesh.c
    ${ARCH_CO}/sfs.c
    ${ARCH_CO}/heal.c
    ${ARCH_CO}/guard.c
    ${ARCH_CO}/degrade.c
    ${ARCH_CO}/interocept.c
    ${ARCH_CO}/conscience.c
    ${ARCH_CO}/vital.c
    ${ARCH_CO}/edf.c
    ${ARCH_CO}/raft.c
    ${ARCH_CO}/spawn.c
    ${ARCH_CO}/moe.c
    ${ARCH_CO}/dtr.c
    ${ARCH_CO}/dtr_train.c
    ${ARCH_CO}/r3_incontext.c
    ${ARCH_CO}/r3_vocab.c
    ${ARCH_CO}/ui_api.c
    ${ARCH_CO}/galaxy.c
    ${ARCH_CO}/gx_sha1.c
    ${ARCH_CO}/tool_pick.c
    ${ARCH_CO}/spec.c
    ${ARCH_CO}/retrieval.c
    ${ARCH_CO}/dkva.c
    ${ARCH_CO}/dmn.c
    ${ARCH_CO}/lm_consolidate.c
    ${ARCH_CO}/lm_self.c
    ${ARCH_CO}/mind_snap.c
    ${ARCH_CO}/self_access.c
    ${ARCH_CO}/ark_profile.c
    ${ARCH_CO}/ga.c
    ${ARCH_CO}/gossip_learn.c
    ${ARCH_CO}/scaling_cert.c
    ${ARCH_CO}/tk_conform.c
    ${ARCH_CO}/rx_bounds_test.c
    ${ARCH_CO}/swarm_stop.c
    ${ARCH_CO}/swarm_leave.c
    ${ARCH_CO}/perm.c
    ${ARCH_CO}/cradle_net.c
    ${ARCH_CO}/mem_store.c
    ${ARCH_CO}/chat.c
    ${ARCH_CO}/dproc.c
    ${ARCH_CO}/tcb_churn.c
    ${ARCH_CO}/kloader_task.c
    ${ARCH_CO}/demo_kdds.c
    ${ARCH_CO}/pfs_block.c
    ${ARCH_CO}/arkfs.c
    ${ARCH_CO}/lookup.c
    ${ARCH_CO}/placement.c
    ${ARCH_CO}/ss6_live.c
    ${ARCH_CO}/organ.c
    ${ARCH_CO}/supernode.c
    ${ARCH_CO}/pfs_repl.c
    ${ARCH_CO}/pfs_dag.c
    ${ARCH_CO}/protect.c
    ${ARCH_CO}/genome.c
    ${ARCH_CO}/ed25519.c
    ${ARCH_CO}/ark_crypto.c
    ${ARCH_CO}/ark_crypto_selftest.c
    ${ARCH_CO}/ark_rec.c
    ${ARCH_CO}/ark_pub.c
    ${ARCH_CO}/ark_peer.c
    ${ARCH_CO}/ark_depo.c
    ${ARCH_CO}/ark_heir.c
    ${ARCH_CO}/ark_life.c
    ${ARCH_CO}/ark_move.c
    ${ARCH_CO}/ark_post.c
    ${ARCH_CO}/ark_claim.c
    ${ARCH_CO}/ark_cust.c
    ${ARCH_CO}/ark_shamir.c
    ${ARCH_CO}/ark_reshare.c
    ${ARCH_CO}/sign.c
    ${ARCH_CO}/compat_ota.c
    ${ARCH_CO}/compat_arkfs_gap.c
    ${ARCH_CO}/gen_succession.c
    ${ARCH_CO}/modver.c
)

# ss6_live.c #includes student.h (SS-6 live remote-expert transport binds the
# student's st_set_remote_expert hook). Host mirrors this with
# `ss6_live.o KERNEL_CFLAGS += -I$(LLM_DIR)`; do the same here so the sibling
# header resolves. All other COMMON_SRC compile clean with the global path.
set_source_files_properties(${ARCH_CO}/ss6_live.c ${ARCH_CO}/organ.c PROPERTIES
    INCLUDE_DIRECTORIES "${ARCH_CO}/llm")

# μT-Kernel 3.0 コア — boot/linux/Makefile の MTK3_KNL_SRCS と同一リスト。
# ADD_PREFIX_KNL_TO_GLOBAL_NAME: sysinit の main() を knl_main() に改名し、
# boot/linux/main_mtk3.c（-Dmain=pkernel_main）と共存させる。
set(MTK3_KNL_SRC
    ${MTK3_KNL}/task.c
    ${MTK3_KNL}/task_manage.c
    ${MTK3_KNL}/task_sync.c
    ${MTK3_KNL}/timer.c
    ${MTK3_KNL}/time_calls.c
    ${MTK3_KNL}/wait.c
    ${MTK3_KNL}/semaphore.c
    ${MTK3_KNL}/eventflag.c
    ${MTK3_KNL}/mailbox.c
    ${MTK3_KNL}/messagebuf.c
    ${MTK3_KNL}/mutex.c
    ${MTK3_KNL}/mempfix.c
    ${MTK3_KNL}/mempool.c
    ${MTK3_KNL}/memory.c
    ${MTK3_KNL}/misc_calls.c
    ${MTK3_KNL}/objname.c
    ${MTK3_KNL}/rendezvous.c
    ${MTK3_KNL}/klock.c
    ${MTK3_KNL}/cpuctl.c
    ${MTK3_KNL}/int.c
    ${MTK3_KNL}/power.c
    ${MTK3_KNL}/device.c
    ${MTK3_KNL}/deviceio.c
    ${MTK3_KNL}/tkinit.c
    ${MTK3}/kernel/sysinit/sysinit.c
    ${MTK3}/kernel/inittask/inittask.c
    ${MTK3}/kernel/tstdlib/string.c
    ${MTK3}/kernel/tstdlib/bitop.c
    ${MTK3_TM}/libtm.c
    ${MTK3_TM}/libtm_printf.c
    ${MTK3_TM}/sysdepend/linux_aarch64/tm_com.c
    ${MTK3_SD}/cpu_cntl.c
    ${MTK3_SD}/interrupt.c
    ${MTK3_SD}/hw_setting.c
    ${MTK3_SD}/devinit.c
    ${MTK3_SD}/power_save.c
    ${MTK3_SD}/dispatch.S
)
set_source_files_properties(${MTK3_KNL_SRC} PROPERTIES
    COMPILE_DEFINITIONS "ADD_PREFIX_KNL_TO_GLOBAL_NAME")

# lib/libc/string は 2.0 廃止と同時に削除（hosted は Bionic/glibc を使用）

# --- generated web assets (galaxy v1 + i18n manifesto, galaxy.md D3/D4) ---
#
# Mirror boot/linux/Makefile's build-time HTML/manifesto -> C array steps so
# the Android .so embeds the SAME bytes (gen_page.py / gen_manifestos.py),
# never drifting from arch/common/web/*. galaxy.c #includes galaxy_page.h;
# ark_profile.c #includes manifesto_page.h; galaxy.c uses ark_profile's
# manifesto accessors, so it depends on manifesto_page.h being present too.
#
# Hosted/Android embeds the FULL ~32-language set (the WebView offers a
# selector + Accept-Language auto-default). The language set is the single
# source of truth in arch/common/web/manifesto_langs.mk; the explicit list
# below is kept in lock-step (CMake cannot include a .mk). A drift here only
# changes WHICH languages embed, never correctness — the host Makefile build
# (boot/linux) is the canonical i18n cert path.
set(GEN_DIR     ${CMAKE_CURRENT_BINARY_DIR}/gen)
set(GALAXY_GEN  ${PK_ROOT}/tools/galaxy/gen_page.py)
set(MANI_GEN    ${PK_ROOT}/tools/galaxy/gen_manifestos.py)
set(WEB         ${ARCH_CO}/web)
set(GALAXY_PAGE ${GEN_DIR}/galaxy_page.h)
set(MANI_PAGE   ${GEN_DIR}/manifesto_page.h)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
file(MAKE_DIRECTORY ${GEN_DIR})

add_custom_command(
    OUTPUT  ${GALAXY_PAGE}
    COMMAND ${Python3_EXECUTABLE} ${GALAXY_GEN} ${WEB}/galaxy.html ${GALAXY_PAGE}
    DEPENDS ${WEB}/galaxy.html ${GALAXY_GEN}
    COMMENT "gen_page.py: galaxy.html -> galaxy_page.h"
    VERBATIM)

# The full hosted language set, lock-stepped with manifesto_langs.mk's
# MANIFESTO_LANGS_FULL. ja (manifesto.txt) is FIRST = canonical/default.
set(MANI_SPECS
    "ja:日本語:${WEB}/manifesto.txt"
    "en:English:${WEB}/manifesto.en.txt"
    "zh-Hans:简体中文:${WEB}/manifesto.zh-Hans.txt"
    "zh-Hant:繁體中文:${WEB}/manifesto.zh-Hant.txt"
    "hi:हिन्दी:${WEB}/manifesto.hi.txt"
    "es:Español:${WEB}/manifesto.es.txt"
    "fr:Français:${WEB}/manifesto.fr.txt"
    "ar:العربية:${WEB}/manifesto.ar.txt"
    "bn:বাংলা:${WEB}/manifesto.bn.txt"
    "pt:Português:${WEB}/manifesto.pt.txt"
    "ru:Русский:${WEB}/manifesto.ru.txt"
    "ur:اردو:${WEB}/manifesto.ur.txt"
    "id:Bahasa Indonesia:${WEB}/manifesto.id.txt"
    "de:Deutsch:${WEB}/manifesto.de.txt"
    "sw:Kiswahili:${WEB}/manifesto.sw.txt"
    "mr:मराठी:${WEB}/manifesto.mr.txt"
    "te:తెలుగు:${WEB}/manifesto.te.txt"
    "tr:Türkçe:${WEB}/manifesto.tr.txt"
    "ta:தமிழ்:${WEB}/manifesto.ta.txt"
    "vi:Tiếng Việt:${WEB}/manifesto.vi.txt"
    "ko:한국어:${WEB}/manifesto.ko.txt"
    "it:Italiano:${WEB}/manifesto.it.txt"
    "th:ไทย:${WEB}/manifesto.th.txt"
    "fil:Filipino:${WEB}/manifesto.fil.txt"
    "pl:Polski:${WEB}/manifesto.pl.txt"
    "fa:فارسی:${WEB}/manifesto.fa.txt"
    "uk:Українська:${WEB}/manifesto.uk.txt"
    "ms:Bahasa Melayu:${WEB}/manifesto.ms.txt"
    "pa:ਪੰਜਾਬੀ:${WEB}/manifesto.pa.txt"
    "ro:Română:${WEB}/manifesto.ro.txt"
    "nl:Nederlands:${WEB}/manifesto.nl.txt"
    "gu:ગુજરાતી:${WEB}/manifesto.gu.txt"
)
# Dependency list = just the manifesto files (re-gen when any changes).
file(GLOB MANI_FILES ${WEB}/manifesto*.txt)
add_custom_command(
    OUTPUT  ${MANI_PAGE}
    COMMAND ${Python3_EXECUTABLE} ${MANI_GEN} ${MANI_PAGE} ${MANI_SPECS}
    DEPENDS ${MANI_FILES} ${MANI_GEN}
    COMMENT "gen_manifestos.py: ${WEB}/manifesto.*.txt -> manifesto_page.h"
    VERBATIM)

add_custom_target(pkernel_web_gen DEPENDS ${GALAXY_PAGE} ${MANI_PAGE})

# galaxy.o needs galaxy_page.h; galaxy.o + ark_profile.o need manifesto_page.h.
set_source_files_properties(${ARCH_CO}/galaxy.c ${ARCH_CO}/ark_profile.c
    PROPERTIES OBJECT_DEPENDS "${GALAXY_PAGE};${MANI_PAGE}")

# --- GPU-1 Vulkan compute backend (Android/host-only accelerator) ---------
#
# Optional GPU matmul. The CPU path stays the permanent reference/fallback;
# this module is a *purely optional* accelerator that must never break a
# device. Two compatibility rules are enforced by the build itself:
#
#   1. libvulkan is NOT linked. gpu_vk.c loads it via dlopen at runtime and
#      resolves every Vulkan entry point with vkGetInstanceProcAddr. So
#      libpkernel.so gets NO libvulkan DT_NEEDED — a device without Vulkan
#      still loads the .so and runs on the CPU. (Verify with:
#      llvm-readelf -d libpkernel.so | grep -i needed  -> no libvulkan.)
#   2. The GLSL compute shader is compiled to SPIR-V AT BUILD TIME (glslc,
#      shipped in the NDK at ${ANDROID_NDK}/shader-tools) and embedded as a
#      C array header. No runtime shader compiler is shipped.
set(GPU_DIR ${CMAKE_CURRENT_SOURCE_DIR}/gpu)

# Locate glslc (the NDK's shaderc-based GLSL->SPIR-V compiler). The host tag
# is x86_64 here (NDK-under-qemu); CMAKE_HOST_SYSTEM_NAME picks the dir.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    set(_NDK_HOST_TAG windows-x86_64)
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(_NDK_HOST_TAG darwin-x86_64)
else()
    set(_NDK_HOST_TAG linux-x86_64)
endif()
find_program(GLSLC_BIN
    NAMES glslc
    HINTS ${ANDROID_NDK}/shader-tools/${_NDK_HOST_TAG}
          ${ANDROID_NDK}/shader-tools
    PATHS ${ANDROID_NDK}/shader-tools/${_NDK_HOST_TAG})
if(NOT GLSLC_BIN)
    message(FATAL_ERROR
        "glslc not found under ${ANDROID_NDK}/shader-tools — needed to compile "
        "the GPU-1 compute shader to SPIR-V. (Ships with NDK r19+.)")
endif()
message(STATUS "GPU-1: glslc = ${GLSLC_BIN}")

set(GPU_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gpu_gen)
file(MAKE_DIRECTORY ${GPU_GEN_DIR})
set(MATMUL_SPV_H ${GPU_GEN_DIR}/matmul_f32_spv.h)
add_custom_command(
    OUTPUT  ${MATMUL_SPV_H}
    COMMAND ${CMAKE_COMMAND}
            -DGLSLC=${GLSLC_BIN}
            -DSRC=${GPU_DIR}/shaders/matmul_f32.comp
            -DOUT=${MATMUL_SPV_H}
            -DSYM=matmul_f32_spv
            -P ${GPU_DIR}/embed_spv.cmake
    DEPENDS ${GPU_DIR}/shaders/matmul_f32.comp ${GPU_DIR}/embed_spv.cmake
    COMMENT "embed_spv: matmul_f32.comp -> SPIR-V header"
    VERBATIM)
add_custom_target(pkernel_gpu_spv DEPENDS ${MATMUL_SPV_H})

set(GPU_SRC ${GPU_DIR}/gpu_vk.c)
# gpu_vk.c #includes matmul_f32_spv.h by bare name from GPU_GEN_DIR.
set_source_files_properties(${GPU_SRC} PROPERTIES OBJECT_DEPENDS ${MATMUL_SPV_H})

# JNI shim. gpu_jni.c is the GPU-UI bridge (availability + enable flag +
# device name -> Kotlin); it calls the dlopen'd backend via gpu_compute.h and
# adds NO libvulkan link, so the .so keeps no libvulkan DT_NEEDED. Android-only:
# there is no host (boot/linux) equivalent, so check_parity stays clean.
set(JNI_SRC ${CMAKE_CURRENT_SOURCE_DIR}/pkernel_jni.c
            ${CMAKE_CURRENT_SOURCE_DIR}/gpu_jni.c)

# student-ABI weak fallbacks. dmn.c (COMMON_SRC) calls student_dmn_consolidate()
# + student_dmn_heldout_loss(), and galaxy.c (COMMON_SRC) calls
# student_chat_generate(). Their STRONG defs live in arch/common/llm/
# student_shell.c, which is HOSTED-ONLY (boot/linux LLM_C_SRCS — it needs the
# real libc/malloc/libm and is NOT in this Android build). Without a definition
# the .so fails to link (undefined symbols). student_stub.c provides WEAK no-op
# defs so the Android link resolves; on the host the strong student_shell.c
# overrides them. This is its OWN list (not COMMON_SRC) so tools/android/
# check_parity.sh stays green: student_shell.c is host-only and lives in the host
# Makefiles' LLM_C_SRCS, which check_parity does not compare against COMMON.
set(LLM_STUB_SRC
    ${ARCH_CO}/llm/student_stub.c
    # Frontier Mouth: Android-bionic links the STUB, not frontier.c (design
    # frontier_mouth §1.3/§4 — "Android-bionic nodes without the companion simply
    # link the stub and are byte-honest baseline nodes forever"). galaxy.c's
    # CONSULT verb + student_shell.c's `student frontier` reference frontier_*
    # here (hosted-guarded, and _TK_HOSTED_LIBC_ IS set on Android); the WEAK
    # no-ops resolve them to a graceful "no mouth" degrade with NO new conscience
    # dependency on the .so. A phone that later wants the real socket adds
    # frontier.c to LLM_STUDENT_SRC (like the two hosted Makefiles).
    ${ARCH_CO}/llm/frontier_stub.c
)

# --- the RESIDENT student engine (wave-android-student) --------------------
# The chat ⑥ + DMN sleep ④ + boot-restore ③ on the phone are POWERED by the
# in-kernel NS-1 Cradle baby. Its STRONG definitions of
#   student_chat_generate / student_dmn_consolidate / student_dmn_heldout_loss /
#   student_dmn_save_count   (which OVERRIDE the weak student_stub.c no-ops —
#   a strong symbol always beats a weak one of the same name), plus
#   student_boot_restore / student_shell_cmd (called by usermain.c with NO weak
#   fallback — previously left UNDEFINED in the Android .so).
# live in arch/common/llm/student_shell.c, which calls the math engine in
# arch/common/llm/student.c.
#
# The chat is pure-A (the student generates on its OWN; SmolLM2 is NOT consulted
# at inference) and the DMN distillation learns from a small COMMITTED teacher-
# byte FIXTURE inside student_shell.c (TEACHER_FIXTURE[], NOT live SmolLM2).
#
# 2026-07-12 (wave-android-buildfix): student_shell.c ALSO now VERIFIES a real
# teacher GGUF before it will call itself a teacher node — it #includes gguf.h/
# forward.h/dev_capacity.h and calls gguf_open()/lm_load()/st_init_device(). So
# the SmolLM2 teacher engine (gguf/quant/pk_parallel/tokenizer/forward/sample/
# llm_shell/dev_capacity/dmoe_bank) is NO LONGER optional — it is linked below in
# LLM_TEACHER_SRC (host LLM_C_SRCS parity, minus the stubbed frontier.c). Under
# the NDK's default -Wl,--no-undefined those references — plus usermain.c's
# unconditional llm_shell_cmd() call — MUST resolve, or the .so fails to link.
#
# OWN list (not COMMON_SRC) so tools/android/check_parity.sh compares it against
# the host LLM_C_SRCS tier (boot/linux Makefile), NOT COMMON_SRC:
# student.c + student_shell.c are the host LLM_C_SRCS tier (boot/linux Makefile),
# which check_parity does NOT compare against COMMON_SRC.
#
# Flags (mirror boot/linux/Makefile LLM_CFLAGS, "one mind one math"):
#   -ffp-contract=off — already global here, but pinned per-source too: Bionic
#     clang FMA contraction vs gcc rounding order is the salty-bug class that
#     broke on-device student TRAINING before (wave-49). One math, both tiers.
#   INCLUDE_DIRECTORIES = the llm dir first (for the sibling student.h). The host
#     LLM_CFLAGS drops every kernel -I so the SYSTEM <stdint.h> wins (the LP64
#     typedef trap). On the NDK/Bionic build that trap does NOT fire — both TUs
#     compile clean with the global kernel include path present (verified: the
#     kernel int64_t == `long long` is type-compatible with Bionic's under clang
#     C11), so we keep the global path and only PREPEND the llm dir. No fragile
#     full-drop needed; the engine itself includes only <stdint.h>/<stddef.h>/
#     <stdlib.h>/<string.h>/<stdio.h> + its sibling header.
set(LLM_STUDENT_SRC
    ${ARCH_CO}/llm/student.c
    ${ARCH_CO}/llm/student_shell.c
    ${ARCH_CO}/llm/cradle.c
    ${ARCH_CO}/llm/held_indep.c
    ${ARCH_CO}/llm/dlb.c
)
set_source_files_properties(${LLM_STUDENT_SRC} PROPERTIES
    COMPILE_OPTIONS "-ffp-contract=off"
    INCLUDE_DIRECTORIES "${ARCH_CO}/llm")

# --- the SmolLM2 TEACHER engine (host LLM_C_SRCS, minus frontier) ----------
# student_shell.c evolved (SS-6 / cradle waves) to VERIFY a real teacher GGUF
# before it will admit to being a teacher node: it #includes gguf.h/forward.h/
# dev_capacity.h and calls gguf_open()/lm_load()/st_init_device(). usermain.c's
# dev console also calls llm_shell_cmd() unconditionally (arch/linux/aarch64/
# usermain.c:1287). Under the NDK's default -Wl,--no-undefined those references
# MUST resolve, so the Android .so needs the same teacher TUs the two host
# Makefiles link (boot/linux LLM_C_SRCS + DMOE_OBJS):
#   gguf/quant/pk_parallel/tokenizer/forward/sample/llm_shell/dev_capacity +
#   dmoe_bank. frontier.c stays STUBBED (frontier_stub.c weak defs — design
#   frontier_mouth §1.3/§4). Same flags as the student tier (-ffp-contract=off,
#   -I llm) which is exactly host LLM_CFLAGS minus -DCRADLE_HAS_CONSCIENCE
#   (only cradle.c reads that macro; the teacher TUs do not).
set(LLM_TEACHER_SRC
    ${ARCH_CO}/llm/gguf.c
    ${ARCH_CO}/llm/quant.c
    ${ARCH_CO}/llm/pk_parallel.c
    ${ARCH_CO}/llm/tokenizer.c
    ${ARCH_CO}/llm/forward.c
    ${ARCH_CO}/llm/sample.c
    ${ARCH_CO}/llm/llm_shell.c
    ${ARCH_CO}/llm/dev_capacity.c
    ${ARCH_CO}/llm/dmoe_bank.c
)
set_source_files_properties(${LLM_TEACHER_SRC} PROPERTIES
    COMPILE_OPTIONS "-ffp-contract=off"
    INCLUDE_DIRECTORIES "${ARCH_CO}/llm")

# pk_text_begin.c / pk_text_end.c stay FIRST / LAST: they bracket p-kernel's
# own .text for the exit dispatch (arch/linux/aarch64/preempt.c checks the
# bracket at boot and keeps the old behaviour if it does not hold).
add_library(pkernel SHARED
    ${ARCH_LX}/aarch64/pk_text_begin.c
    ${BOOT} ${ARCH_SRC} ${ARCH_SHARED_SRC} ${RELAY_SRC} ${COMMON_SRC}
    ${MTK3_KNL_SRC} ${GPU_SRC} ${JNI_SRC}
    ${LLM_STUDENT_SRC} ${LLM_TEACHER_SRC} ${LLM_STUB_SRC}
    ${ARCH_LX}/aarch64/pk_text_end.c)

# galaxy_page.h / manifesto_page.h live in the generated dir; galaxy.c and
# ark_profile.c #include them by bare name. gpu_gen holds the SPIR-V header.
target_include_directories(pkernel PRIVATE ${GEN_DIR} ${GPU_GEN_DIR} ${GPU_DIR})
add_dependencies(pkernel pkernel_web_gen pkernel_gpu_spv)

# --- GPU-1 device-test harness (standalone arm64 exe for /data/local/tmp) --
# Built alongside the .so so it cross-compiles for the SAME arm64 target.
# It links ONLY gpu_vk.c + its own CPU reference (no kernel, no JNI). Push it
# to the S25 with adb and run it on the real Adreno (design doc §4.1).
add_executable(gpu_test ${GPU_DIR}/gpu_test.c ${GPU_SRC})
set_source_files_properties(${GPU_DIR}/gpu_test.c PROPERTIES
    OBJECT_DEPENDS ${MATMUL_SPV_H})
target_include_directories(gpu_test PRIVATE ${GPU_GEN_DIR} ${GPU_DIR})
add_dependencies(gpu_test pkernel_gpu_spv)
# log only on Android; dl for dlopen. NO libvulkan link (dlopen at runtime).
if(ANDROID)
    target_link_libraries(gpu_test log dl m)
else()
    target_link_libraries(gpu_test dl m)
endif()

# Bionic's libc + posix timers (timer_create lives there); no -lrt.
target_link_libraries(pkernel log android)
