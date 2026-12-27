#!/usr/bin/env python3
"""b7_teach.py - the teacher's side of B7's first learning step (needs torch + transformers).

The teacher: llm-jp/llm-jp-3-150m-instruct3 (Apache-2.0, research/b7-learn1.md section 1),
read from a local directory. The prompt, the form and the tag draw are
b7_learn.py's; this file only samples. Every output file gets a sidecar
<out>.meta.json: the model id, the sha256 of each model file, the decoding
settings, the seeds, the versions, the time and the bytes per second.
The licence of the teacher's instruction data (ichikara-instruction and others)
is NOT confirmed (audit-333): it is recorded as "unconfirmed".

  b7_teach.py nouns --model DIR --count N --seed S --out FILE
      the noun table (one noun per line, 2..4 kana/kanji characters)
  b7_teach.py convs --model DIR --nouns FILE --count N --seed S --out FILE.jsonl
                    [--batch B] [--threads T] [--seconds SEC]
      conversations in the bundle's form; stops after N tries or SEC seconds
"""
import argparse
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_learn as L  # noqa: E402

MODEL_ID = "llm-jp/llm-jp-3-150m-instruct3"
TEMPERATURE = 0.8
TOP_P = 0.95
MAX_NEW = 64
NOUN_MAX_NEW = 48     # the noun table (12-28: the meta used to say 64, audit-340)


def sha_files(d):
    out = {}
    for n in sorted(os.listdir(d)):
        p = os.path.join(d, n)
        if os.path.isfile(p):
            h = hashlib.sha256()
            with open(p, "rb") as f:
                for b in iter(lambda: f.read(1 << 20), b""):
                    h.update(b)
            out[n] = h.hexdigest()
    return out


def load(model_dir, threads):
    import torch
    from transformers import AutoModelForCausalLM, AutoTokenizer
    torch.set_num_threads(threads)
    tok = AutoTokenizer.from_pretrained(model_dir)
    tok.padding_side = "left"
    if tok.pad_token is None:
        tok.pad_token = tok.eos_token
    model = AutoModelForCausalLM.from_pretrained(model_dir, torch_dtype=torch.float32)
    model.eval()
    return torch, tok, model


def sample(torch, tok, model, prompts, seed, max_new=None):
    """A sample stops at the first blank line (the end of one conversation or list)."""
    torch.manual_seed(seed)
    enc = tok(prompts, return_tensors="pt", padding=True)
    with torch.no_grad():
        out = model.generate(**enc, do_sample=True, temperature=TEMPERATURE, top_p=TOP_P,
                             max_new_tokens=max_new or MAX_NEW, pad_token_id=tok.pad_token_id,
                             stop_strings=["\n\n"], tokenizer=tok)
    n = enc["input_ids"].shape[1]
    return [tok.decode(o[n:], skip_special_tokens=True) for o in out]


NOUN_PROMPT = "身の回りにある物の名前を、一行に一つずつ書く。\n- 傘\n- 時計\n- みかん\n- "


def _is_noun(w):
    if not (2 <= len(w) <= 4):
        return False
    for ch in w:
        o = ord(ch)
        kana = 0x3041 <= o <= 0x30FA or o == 0x30FC
        kanji = 0x4E00 <= o <= 0x9FFF
        if not (kana or kanji):
            return False
    return True


def meta(args, extra):
    import torch
    import transformers
    m = {"model": MODEL_ID, "model_files_sha256": sha_files(args.model),
         "instruction_data_licence": "unconfirmed (audit-333: ichikara-instruction card needs a login)",
         "temperature": TEMPERATURE, "top_p": TOP_P, "max_new_tokens": MAX_NEW,
         "batch": args.batch, "threads": args.threads,
         "seed": args.seed, "torch": torch.__version__, "transformers": transformers.__version__,
         "prompt_sha256": hashlib.sha256(L.prompt("札").encode("utf-8")).hexdigest()}
    m.update(extra)
    with open(args.out + ".meta.json", "w", encoding="utf-8") as f:
        json.dump(m, f, ensure_ascii=False, indent=1)


def cmd_nouns(args):
    torch, tok, model = load(args.model, args.threads)
    t0 = time.time()
    seen, order, tries = set(), [], 0
    while len(order) < args.count and tries < args.count * 4:
        if args.seconds and time.time() - t0 > args.seconds:
            break
        outs = sample(torch, tok, model, [NOUN_PROMPT] * args.batch, args.seed * 1000 + tries, max_new=NOUN_MAX_NEW)
        tries += 1
        for o in outs:
            for ln in ("- " + o).split("\n"):
                w = ln[2:].strip() if ln.startswith("- ") else ""
                if _is_noun(w) and w not in seen:
                    seen.add(w)
                    order.append(w)
    order = order[:args.count]
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("# made by %s, b7_teach.py nouns --seed %d (%s)\n" % (MODEL_ID, args.seed, time.strftime("%Y-%m-%d")))
        for w in order:
            f.write(w + "\n")
    meta(args, {"kind": "nouns", "max_new_tokens": NOUN_MAX_NEW, "kept": len(order), "batches": tries, "seconds": round(time.time() - t0, 1)})
    print("[b7-teach] nouns: %d in %d batches, %.0f s" % (len(order), tries, time.time() - t0))
    return 0


def cmd_convs(args):
    torch, tok, model = load(args.model, args.threads)
    nouns = L.load_nouns(args.nouns)
    tags = L.draw_tags(nouns, args.count, args.seed)
    t0 = time.time()
    kept, why, raw = 0, {}, 0
    done = 0
    with open(args.out, "w", encoding="utf-8") as f:
        while done < len(tags):
            if args.seconds and time.time() - t0 > args.seconds:
                break
            batch = tags[done:done + args.batch]
            s = args.seed * 1000000 + done
            outs = sample(torch, tok, model, [L.prompt(t) for t in batch], s)
            for i, (t, o) in enumerate(zip(batch, outs)):
                raw += len(o.encode("utf-8"))
                c, r = L.parse("A:" + o, t)
                if r:
                    why[r] = why.get(r, 0) + 1
                    continue
                c["seed"] = s
                c["at"] = done + i
                f.write(json.dumps(c, ensure_ascii=False) + "\n")
                kept += 1
            done += len(batch)
            f.flush()
    sec = time.time() - t0
    kb = 0
    with open(args.out, encoding="utf-8") as f:
        for ln in f:
            if ln.strip():
                kb += len(L.render(json.loads(ln)))
    meta(args, {"kind": "convs", "tries": done, "kept": kept, "dropped": why, "seconds": round(sec, 1),
                "kept_bytes": kb, "kept_bytes_per_s": round(kb / sec, 1) if sec else None,
                "raw_bytes_per_s": round(raw / sec, 1) if sec else None,
                "nouns_sha256": hashlib.sha256(open(args.nouns, "rb").read()).hexdigest()})
    print("[b7-teach] convs: tried %d kept %d (%d bytes) in %.0f s = %.1f kept B/s; dropped %s" % (
        done, kept, kb, sec, kb / sec if sec else 0, json.dumps(why, sort_keys=True)))
    return 0


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["nouns", "convs"])
    ap.add_argument("--model", required=True)
    ap.add_argument("--nouns")
    ap.add_argument("--count", type=int, required=True)
    ap.add_argument("--seed", type=int, required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--batch", type=int, default=16)
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--seconds", type=float, default=0)
    args = ap.parse_args(argv)
    return cmd_nouns(args) if args.cmd == "nouns" else cmd_convs(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
