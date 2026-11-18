#!/usr/bin/env python3
"""Extract plain text from a MediaWiki XML dump (.xml or .xml.bz2).

Usage: extract_wiki.py dump.xml.bz2 [--max-pages N] > text.txt

Streams the dump (constant memory), drops redirects and non-article namespaces,
and strips the most common wikitext markup. Output: one paragraph per line.
"""
import argparse, bz2, re, sys
import xml.etree.ElementTree as ET

TEMPLATE = re.compile(r"\{\{[^{}]*\}\}")
TABLE = re.compile(r"\{\|.*?\|\}", re.S)
REF = re.compile(r"<ref[^>]*?/>|<ref[^>]*?>.*?</ref>", re.S)
TAG = re.compile(r"<[^>]+>")
LINK = re.compile(r"\[\[(?:[^\]|]*\|)?([^\]]*)\]\]")
EXT = re.compile(r"\[https?://\S+(?:\s+([^\]]*))?\]")
FILELINK = re.compile(r"\[\[(?:File|Image|檔案|文件|图像|圖像|分类|分類|Category):[^\]]*\]\]", re.I)
QUOTE = re.compile(r"'{2,}")
HEAD = re.compile(r"^=+.*?=+\s*$")
CONVERT = re.compile(r"-\{(?:[^{}|]*\|)?(?:[^{}:]*:)?([^{}]*?)(?:;[^{}]*)?\}-")


def clean(text):
    text = REF.sub("", text)
    for _ in range(4):
        text = TEMPLATE.sub("", text)
    text = TABLE.sub("", text)
    text = FILELINK.sub("", text)
    text = LINK.sub(r"\1", text)
    text = EXT.sub(lambda m: m.group(1) or "", text)
    text = CONVERT.sub(r"\1", text)
    text = TAG.sub("", text)
    text = QUOTE.sub("", text)
    out = []
    for line in text.splitlines():
        line = line.strip()
        if not line or HEAD.match(line) or line[0] in "*#:;|!{}":
            continue
        out.append(line)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump")
    ap.add_argument("--max-pages", type=int, default=0)
    a = ap.parse_args()
    opener = bz2.open if a.dump.endswith(".bz2") else open
    pages = 0
    with opener(a.dump, "rb") as f:
        for _, elem in ET.iterparse(f, events=("end",)):
            if not elem.tag.endswith("}page"):
                continue
            ns = elem.find("{*}ns")
            if ns is not None and ns.text == "0" and elem.find("{*}redirect") is None:
                t = elem.find("{*}revision/{*}text")
                if t is not None and t.text:
                    for line in clean(t.text):
                        sys.stdout.write(line + "\n")
                    pages += 1
            elem.clear()
            if a.max_pages and pages >= a.max_pages:
                break
    print(f"pages: {pages}", file=sys.stderr)


if __name__ == "__main__":
    main()
