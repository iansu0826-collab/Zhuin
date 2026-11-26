"""Build the compact Traditional-Chinese character vocabulary for the distilled student LM.

Extracts all single CJK Unified Ideographs and common Chinese punctuation from the
CKIP GPT2 vocabulary (`rerank_vocab.txt` or Hugging Face `bert-base-chinese`), plus
reserved special tokens (`[PAD]`, `[BOS]`, `[UNK]`, `[EN]`, `[NUM]`), padded to a
multiple of 64 for SIMD / Tensor Core efficiency.

Outputs a TSV file (`vocab.tsv`):
    student_id<TAB>token<TAB>teacher_id

Every CJK character maps 1:1 to its CKIP GPT2 teacher token ID, enabling exact
character-level KL distillation with ~65% smaller embedding & lm_head matrices.

Usage:
    python tools/distill/build_vocab.py --out data/distill/vocab.tsv
    python tools/distill/build_vocab.py --teacher-vocab "C:\\Program Files\\Zhuin\\0.14.1\\model\\rerank\\rerank_vocab.txt" --out data/distill/vocab.tsv
"""
import argparse
import os
import pathlib
import sys


SPECIAL_TOKENS = [
    ("[PAD]", "[PAD]"),
    ("[BOS]", "[CLS]"),
    ("[UNK]", "[UNK]"),
    ("[EN]", "[UNK]"),
    ("[NUM]", "[UNK]"),
]

# Common Traditional Chinese / punctuation characters kept so the student can later
# handle multi-clause 64-char context cleanly.
PUNCT_CHARS = list("，。、；：？！「」『』（）—…《》〈〉【】·～—－,.!?;:()[]\"'-/ ")


def load_teacher_vocab(path: str | None) -> list[str]:
    if path and os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            return [line.rstrip("\r\n") for line in f]
    # Auto-detect installed Zhuin model on Windows if present
    pf = os.environ.get("ProgramFiles", r"C:\Program Files")
    zhuin_root = pathlib.Path(pf) / "Zhuin"
    if zhuin_root.is_dir():
        candidates = sorted(zhuin_root.glob("*/model/rerank/rerank_vocab.txt"), reverse=True)
        if candidates:
            print(f"Using installed teacher vocab: {candidates[0]}", file=sys.stderr)
            with open(candidates[0], encoding="utf-8") as f:
                return [line.rstrip("\r\n") for line in f]
    # Fall back to Hugging Face Hub
    import huggingface_hub

    dl = huggingface_hub.hf_hub_download("ckiplab/gpt2-base-chinese", "vocab.txt")
    print(f"Downloaded teacher vocab: {dl}", file=sys.stderr)
    with open(dl, encoding="utf-8") as f:
        return [line.rstrip("\r\n") for line in f]


def is_cjk(ch: str) -> bool:
    cp = ord(ch)
    return 0x4E00 <= cp <= 0x9FFF or 0x3400 <= cp <= 0x4DBF


def build_vocab(teacher_tokens: list[str], pad_multiple: int = 64) -> list[tuple[int, str, int]]:
    t2id = {tok: i for i, tok in enumerate(teacher_tokens)}
    unk_tid = t2id["[UNK]"]

    rows: list[tuple[int, str, int]] = []
    seen: set[str] = set()

    for stok, ttok in SPECIAL_TOKENS:
        rows.append((len(rows), stok, t2id.get(ttok, unk_tid)))
        seen.add(stok)

    # Punctuation present in teacher vocab
    for ch in PUNCT_CHARS:
        if ch not in seen and ch in t2id:
            rows.append((len(rows), ch, t2id[ch]))
            seen.add(ch)

    # All single CJK characters in teacher vocab (preserving teacher frequency/codepoint order)
    for tid, tok in enumerate(teacher_tokens):
        if len(tok) == 1 and is_cjk(tok) and tok not in seen:
            rows.append((len(rows), tok, tid))
            seen.add(tok)

    # Pad to multiple of 64 with reserved slots (mapped to [PAD], masked out during loss)
    if pad_multiple > 1:
        rem = len(rows) % pad_multiple
        if rem != 0:
            for k in range(pad_multiple - rem):
                rows.append((len(rows), f"[RSV{k}]", t2id["[PAD]"]))

    return rows


def load_student_vocab(path: str) -> tuple[dict[str, int], list[str], list[int]]:
    """Returns (tok_to_id, id_to_tok, student_to_teacher_ids)."""
    tok_to_id: dict[str, int] = {}
    id_to_tok: list[str] = []
    s2t: list[int] = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            sid_s, tok, tid_s = line.split("\t")
            sid = int(sid_s)
            tid = int(tid_s)
            assert sid == len(id_to_tok), f"non-contiguous student id {sid}"
            tok_to_id[tok] = sid
            id_to_tok.append(tok)
            s2t.append(tid)
    return tok_to_id, id_to_tok, s2t


def main() -> None:
    p = argparse.ArgumentParser(description="Build compact Traditional-Chinese character vocab.")
    p.add_argument("--teacher-vocab", default=None, help="Path to rerank_vocab.txt / vocab.txt")
    p.add_argument("--out", required=True, help="Output TSV path (e.g. data/distill/vocab.tsv)")
    p.add_argument("--pad-multiple", type=int, default=64)
    a = p.parse_args()

    teacher_tokens = load_teacher_vocab(a.teacher_vocab)
    rows = build_vocab(teacher_tokens, pad_multiple=a.pad_multiple)

    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# student_id\ttoken\tteacher_id\n")
        for sid, tok, tid in rows:
            f.write(f"{sid}\t{tok}\t{tid}\n")

    n_cjk = sum(1 for _, tok, _ in rows if len(tok) == 1 and is_cjk(tok))
    print(f"Wrote {len(rows)} tokens ({n_cjk} CJK chars, teacher vocab {len(teacher_tokens)}) -> {a.out}")


if __name__ == "__main__":
    main()
