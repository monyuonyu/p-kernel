#!/usr/bin/env python3
"""tests/llm/organ_tiny.py <out.gguf> [seed] - a small model for the organ's live run in CI.

SmolLM2's form (30 layers, tied Q8_0 embedding, one K/V head for three Q heads), 288 wide so that a
hidden state is two parts of unequal length, random int8 weights. It says nothing sensible; it only
has to give a long, varied and exactly repeatable sequence. Standard library only, about 28 MB."""
import random
import struct
import sys

L, D, H, KV, FF, VOCAB, CTX = 30, 288, 9, 3, 512, 20800, 256      # head_dim 32; ids of organ_live.py < 20800


def s(x):
    return struct.pack('<Q', len(x)) + x.encode()


def u32(k, v):
    return s(k) + struct.pack('<II', 4, v)


def f32(k, v):
    return s(k) + struct.pack('<If', 6, v)


def main():
    rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    scale = struct.pack('<e', 1 / 1024)

    def q8(ni, no):                         # ggml Q8_0: 32 weights = a half-float scale and 32 int8
        raw = rnd.randbytes(ni * no)
        return b''.join(scale + raw[i:i + 32] for i in range(0, len(raw), 32))

    one = struct.pack('<%df' % D, *[1.0] * D)
    t = [('token_embd.weight', (D, VOCAB), 8, q8(D, VOCAB)), ('output_norm.weight', (D,), 0, one)]
    hd = D // H
    for i in range(L):
        b = 'blk.%d.' % i
        t += [(b + 'attn_norm.weight', (D,), 0, one), (b + 'ffn_norm.weight', (D,), 0, one)]
        for n, ni, no in (('attn_q', D, D), ('attn_k', D, KV * hd), ('attn_v', D, KV * hd), ('attn_output', D, D),
                          ('ffn_gate', D, FF), ('ffn_up', D, FF), ('ffn_down', FF, D)):
            t.append((b + n + '.weight', (ni, no), 8, q8(ni, no)))
    meta = [s('general.architecture') + struct.pack('<I', 8) + s('llama'), u32('llama.block_count', L),
            u32('llama.embedding_length', D), u32('llama.attention.head_count', H), u32('llama.attention.head_count_kv', KV),
            u32('llama.feed_forward_length', FF), u32('llama.context_length', CTX), f32('llama.rope.freq_base', 10000.0),
            f32('llama.attention.layer_norm_rms_epsilon', 1e-5)]
    head = b'GGUF' + struct.pack('<IQQ', 3, len(t), len(meta)) + b''.join(meta)
    off, body = 0, []
    for name, dims, ty, data in t:
        head += s(name) + struct.pack('<I', len(dims)) + struct.pack('<%dQ' % len(dims), *dims) + struct.pack('<IQ', ty, off)
        data += b'\0' * (-len(data) % 32)
        off += len(data)
        body.append(data)
    with open(sys.argv[1], 'wb') as f:
        f.write(head + b'\0' * (-len(head) % 32))
        f.writelines(body)


if __name__ == '__main__':
    main()
