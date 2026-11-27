"""Build the standalone single-file offline HTML demo (`web/zhuin-demo-offline.html`).

Embeds gzip-compressed Base64 payloads of:
  - target/wasm32-unknown-unknown/release/zhuin_wasm.wasm
  - web/web-model.bin
  - build/model-0.15.1/rerank/rerank.zlm
  - build/model-0.15.1/rerank/vocab.tsv
directly into `web/index.html`, so double-clicking `web/zhuin-demo-offline.html`
from `file://` works 100% offline with zero network requests and no HTTP server.
"""
from __future__ import annotations

import base64
import gzip
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def gz_b64(path: str) -> tuple[str, int, int]:
    with open(path, "rb") as f:
        raw = f.read()
    comp = gzip.compress(raw, compresslevel=9)
    return base64.b64encode(comp).decode("ascii"), len(raw), len(comp)


def main() -> None:
    wasm_path = os.path.join(ROOT, "target", "wasm32-unknown-unknown", "release", "zhuin_wasm.wasm")
    model_path = os.path.join(ROOT, "web", "web-model.bin")
    zlm_path = os.path.join(ROOT, "build", "model-0.15.1", "rerank", "rerank.zlm")
    vocab_path = os.path.join(ROOT, "build", "model-0.15.1", "rerank", "vocab.tsv")
    tmpl_path = os.path.join(ROOT, "web", "index.html")
    out_path = os.path.join(ROOT, "web", "zhuin-demo-offline.html")

    for p in (wasm_path, model_path, zlm_path, vocab_path, tmpl_path):
        if not os.path.isfile(p):
            print(f"missing required file: {p}", file=sys.stderr)
            sys.exit(1)

    assets = {}
    for key, path in [
        ("wasm.gz", wasm_path),
        ("model.gz", model_path),
        ("zlm.gz", zlm_path),
        ("vocab.gz", vocab_path),
    ]:
        b64, raw_n, comp_n = gz_b64(path)
        assets[key] = b64
        print(f"  {key:10s}: {raw_n/1e6:6.2f} MB -> {comp_n/1e6:5.2f} MB gz ({len(b64)/1e6:5.2f} MB b64)")

    with open(tmpl_path, encoding="utf-8") as f:
        html = f.read()

    marker = "/*__ZHUIN_EMBED_PLACEHOLDER__*/ null"
    if marker not in html:
        print("placeholder marker not found in web/index.html", file=sys.stderr)
        sys.exit(1)

    out_html = html.replace(marker, json.dumps(assets, separators=(",", ":")), 1)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write(out_html)
    print(f"wrote {out_path} ({os.path.getsize(out_path)/1e6:.2f} MB)")


if __name__ == "__main__":
    main()
