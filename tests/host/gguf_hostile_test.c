/*
 * gguf_hostile_test.c - a GGUF is a file from outside: lm_load must refuse one
 * whose numbers would make the forward divide by 0 or leave its buffers.
 * Each case is a one-layer F32 file made here; it runs in a child, so that a
 * crash or an ASan report is one red line. Built by run_llm_unit.sh.
 */
#include "../../arch/common/llm/forward.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned char B[1 << 20]; static size_t nb;
static void put(const void *p, size_t n) { memcpy(B + nb, p, n); nb += n; }
static void u32(uint32_t v) { put(&v, 4); }
static void u64(uint64_t v) { put(&v, 8); }
static void str(const char *s) { u64(strlen(s)); put(s, strlen(s)); }
static void kv(const char *k, uint32_t v) { str(k); u32(4); u32(v); }

enum { OK, HEADS0, KV0, HEADS_ODD, LAYERS0, WIDE_V, WIDE_UP, SHORT_NORM, DIM_2P32, WRAP, ZERO_DIM, NCASE };
static const char *const name[NCASE] = { "a good file runs, and an unknown token id is refused", "head_count 0", "head_count_kv 0",
    "head_count does not divide the width", "block_count 0", "attn_v wider than the config",
    "ffn_up wider than the config", "a norm of 1 element", "a dim of 2^32 + the right one",
    "a size that wraps to 0", "a third dim of 0" };

static void make(int c, const char *path)
{
    enum { D = 64 };
    static const char *const tn[11] = { "token_embd", "output_norm", "blk.0.attn_norm", "blk.0.attn_q", "blk.0.attn_k",
        "blk.0.attn_v", "blk.0.attn_output", "blk.0.ffn_norm", "blk.0.ffn_gate", "blk.0.ffn_down", "blk.0.ffn_up" };
    nb = 0;
    put("GGUF", 4); u32(3); u64(11); u64(6);
    kv("llama.block_count", c == LAYERS0 ? 0 : 1);
    kv("llama.embedding_length", D);
    kv("llama.attention.head_count", c == HEADS0 ? 0 : c == HEADS_ODD ? 3 : 2);
    kv("llama.attention.head_count_kv", c == KV0 ? 0 : c == HEADS_ODD ? 3 : 2);
    kv("llama.feed_forward_length", D);
    kv("llama.context_length", 16);
    uint64_t off = 0;
    for (int i = 0; i < 11; i++) {
        int norm = i == 1 || i == 2 || i == 7;
        uint64_t d0 = D, d1 = i == 0 ? 8 : D, sz;
        if (c == WIDE_V && i == 5) d1 += 512;
        if (c == WIDE_UP && i == 10) d1 += 512;
        if (c == SHORT_NORM && i == 7) d0 = 1;
        sz = 4 * d0 * (norm ? 1 : d1);
        if (c == DIM_2P32 && i == 10) d1 += 1ull << 32;        /* the last tensor: 2^38 floats named */
        if (c == WRAP && i == 10) { d0 = (1ull << 32) + D; d1 = 1ull << 32; }
        char full[64]; snprintf(full, sizeof full, "%s.weight", tn[i]);
        str(full);
        u32(norm ? 1 : c == ZERO_DIM && i == 10 ? 3 : 2);
        u64(d0);
        if (!norm) u64(d1);
        if (!norm && c == ZERO_DIM && i == 10) { u64(0); sz = 0; }
        u32(0); u64(off);
        off += sz;
    }
    while (nb % 32) B[nb++] = 0;
    memset(B + nb, 0, off); nb += off;
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(B, 1, nb, f) != nb) exit(2);
    fclose(f);
}

int main(int argc, char **argv)
{
    int fail = 0;
    if (argc < 2) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int c = 0; c < NCASE; c++) {
        make(c, argv[1]);
        pid_t p = fork();
        if (p == 0) {
            gguf_file g; lm_model m;
            if (gguf_open(&g, argv[1]) != GGUF_OK) _exit(c == OK);
            int rc = lm_load(&m, &g);
            if (rc != LM_OK) _exit(c == OK);
            rc = lm_forward(&m, 1);
            if (rc != LM_OK || c != OK) _exit(1);
            /* ids the file's tokenizer may name and the table does not have */
            if (lm_forward(&m, 8) == LM_OK || lm_forward(&m, 5000000) == LM_OK || lm_forward(&m, -1) == LM_OK) _exit(1);
            _exit(0);
        }
        int st = 0;
        waitpid(p, &st, 0);
        int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("  %s  [gguf-hostile] %s%s\n", ok ? "PASS" : "FAIL", c == OK ? "" : "refused: ", name[c]);
        fail += !ok;
    }
    unlink(argv[1]);
    return fail != 0;
}
