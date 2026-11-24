"""Offline experiment: rerank the engine's n-best with a neural LM (CKIP GPT2).

Input: files from `cargo run --release -p zhuin-core --example nbest_dump -- <model dir> <test.tsv> 10`
(index<TAB>expected<TAB>candidate<TAB>ngram score).

  python rerank_gpt2.py score  --model ckiplab/gpt2-base-chinese  nbest/ptt.tsv ...   # -> *.lm.tsv cache
  python rerank_gpt2.py tune   nbest/ptt.tsv ...                                       # sweep weight

Final score = ngram score + w * GPT2 log P(candidate). Selections/100 chars counts each maximal run of
wrong characters in the top-1 result once, like `zhuin eval` (crates/zhuin-core/src/eval.rs).
"""
import argparse
import collections
import math
import sys
import time


def load_nbest(path):
    groups = collections.OrderedDict()
    for line in open(path, encoding="utf-8"):
        i, gold, cand, score = line.rstrip("\n").split("\t")
        groups.setdefault(i, (gold, []))[1].append([cand, float(score)])
    return groups


def lm_path(path, tag):
    return path.rsplit(".", 1)[0] + f".{tag}.lm.tsv"


def cmd_score(a):
    import huggingface_hub
    import torch
    from transformers import BertTokenizerFast, GPT2Config, GPT2LMHeadModel

    dev = "cuda" if torch.cuda.is_available() and not a.cpu else "cpu"
    tok = BertTokenizerFast.from_pretrained("bert-base-chinese")
    # CKIP ships only pytorch_model.bin, whose loader crashes in transformers 5: load the weights by hand.
    model = GPT2LMHeadModel(GPT2Config.from_pretrained(a.model))
    weights = huggingface_hub.hf_hub_download(a.model, "pytorch_model.bin")
    model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True), strict=False)
    model.tie_weights()
    model = model.to(dev).eval()
    if dev == "cuda":
        model = model.half()
    tag = a.model.split("/")[-1]
    for path in a.files:
        groups = load_nbest(path)
        cands = [c for _, cs in groups.values() for c, _ in cs]
        uniq = sorted(set(cands), key=len)
        scores = {}
        t0 = time.time()
        for b in range(0, len(uniq), a.batch):
            batch = uniq[b:b + a.batch]
            enc = tok(batch, return_tensors="pt", padding=True, add_special_tokens=False)
            ids = enc["input_ids"]
            cls = torch.full((ids.size(0), 1), tok.cls_token_id)
            ids = torch.cat([cls, ids], 1).to(dev)
            mask = torch.cat([torch.ones_like(cls), enc["attention_mask"]], 1).to(dev)
            with torch.no_grad():
                logits = model(input_ids=ids, attention_mask=mask).logits.float()
            lp = torch.log_softmax(logits[:, :-1], -1).gather(2, ids[:, 1:, None])[..., 0]
            lp = (lp * mask[:, 1:]).sum(1)
            for s, v in zip(batch, lp.tolist()):
                scores[s] = v
        dt = time.time() - t0
        out = lm_path(path, tag)
        with open(out, "w", encoding="utf-8") as f:
            for s, v in scores.items():
                f.write(f"{s}\t{v:.4f}\n")
        print(f"{path}: {len(uniq)} candidates in {dt:.1f}s on {dev} -> {out}", file=sys.stderr)


def evaluate(groups, lm, w, nbest):
    sel = chars = top1 = 0
    for gold, cs in groups.values():
        cs = cs[:nbest]
        best = max(cs, key=lambda c: c[1] + w * lm[c[0]])[0]
        chars += len(gold)
        top1 += best == gold
        if len(best) != len(gold):
            sel += 1
            continue
        run = False
        for g, o in zip(gold, best):
            if g != o:
                sel += not run
                run = True
            else:
                run = False
    return 100 * sel / chars, 100 * top1 / len(groups)


def cmd_tune(a):
    tag = a.model.split("/")[-1]
    sets = []
    for path in a.files:
        lm = {}
        for line in open(lm_path(path, tag), encoding="utf-8"):
            s, v = line.rstrip("\n").split("\t")
            lm[s] = float(v)
        groups = load_nbest(path)
        oracle = 100 * sum(any(c == g for c, _ in cs[:a.nbest]) for g, cs in groups.values()) / len(groups)
        sets.append((path.replace("\\", "/").split("/")[-1], groups, lm, oracle))
    print("w      " + "  ".join(f"{n:>22}" for n, *_ in sets) + "     (selections/100 chars, top1%)")
    print("oracle " + "  ".join(f"{'top%d %.2f%%' % (a.nbest, o):>22}" for *_, o in sets))
    for w in a.weights:
        row = [evaluate(g, lm, w, a.nbest) for _, g, lm, _ in sets]
        print(f"{w:<6} " + "  ".join(f"{s:>12.2f} {t:>8.2f}%" for s, t in row))


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("score")
    s.add_argument("files", nargs="+")
    s.add_argument("--model", default="ckiplab/gpt2-base-chinese")
    s.add_argument("--batch", type=int, default=64)
    s.add_argument("--cpu", action="store_true")
    t = sub.add_parser("tune")
    t.add_argument("files", nargs="+")
    t.add_argument("--model", default="ckiplab/gpt2-base-chinese")
    t.add_argument("--nbest", type=int, default=10)
    t.add_argument("--weights", type=float, nargs="+",
                   default=[0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.8, 1.0, 1.5, 2.0, 5.0, 100.0])
    a = p.parse_args()
    {"score": cmd_score, "tune": cmd_tune}[a.cmd](a)


if __name__ == "__main__":
    main()
