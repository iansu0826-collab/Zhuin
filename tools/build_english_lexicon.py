#!/usr/bin/env python3
"""Build the compact English word-frequency table embedded in zhuin-core
(crates/zhuin-core/data/english_words.txt).

Primary source:
  FrequencyWords (OpenSubtitles 2018), https://github.com/hermitdave/FrequencyWords
  content/2018/en/en_50k.txt  (CC BY-SA 4.0, see data/english_LICENSE.txt)

Supplemented with curated modern tech, brand, software, and Taiwan everyday
English terms not present (or under-represented) in 2018 movie subtitles.

Output format (strictly sorted by ASCII word for zero-allocation binary search):
  <word> <tier>
where <word> is lowercase ASCII [a-z]+ and <tier> is '1'..'9' (higher = more common).

Usage:
  python tools/build_english_lexicon.py en_50k.txt > crates/zhuin-core/data/english_words.txt
"""
import math
import re
import sys

# Allowed 1-letter words (high-frequency English words).
ALLOWED_1 = {"a", "i"}

# Genuine 2-letter English words & common tech/region acronyms used in Taiwan.
# Filters out noisy 2-letter subtitle artifacts (ck, nk, ek, tk, ep, sk, ak, ...)
# that collide with common Bopomofo syllables.
ALLOWED_2 = {
    # Standard English 2-letter words
    "ad", "ah", "am", "an", "as", "at", "aw", "ax", "be", "bi", "by", "do",
    "eh", "el", "em", "en", "er", "ew", "ex", "fa", "go", "ha", "he", "hi",
    "hm", "ho", "id", "if", "in", "is", "it", "jo", "la", "li", "lo", "ma",
    "me", "mi", "mm", "mo", "mu", "my", "na", "no", "nu", "of", "oh", "ok",
    "om", "on", "op", "or", "os", "ow", "ox", "oy", "pa", "pe", "pi", "po",
    "re", "sh", "si", "so", "ta", "ti", "to", "uh", "um", "un", "up", "us",
    "we", "wo", "ya", "ye", "yo",
    # Common tech, brand, unit & region acronyms
    "ai", "al", "ap", "ar", "au", "br", "ca", "cc", "cd", "ch", "ci", "cn",
    "co", "cp", "cs", "cv", "db", "de", "dj", "dl", "dm", "dr", "es", "eu",
    "ez", "fb", "fi", "fm", "fr", "fu", "gb", "gg", "gh", "gl", "hd", "hk",
    "hr", "ic", "ig", "io", "ip", "jp", "js", "kb", "kr", "kw", "ls", "mb",
    "md", "ml", "mp", "mr", "ms", "mv", "mx", "nl", "nz", "pc", "ph", "pm",
    "pr", "ps", "pt", "py", "qa", "qq", "rb", "rd", "rm", "rs", "ru", "sd",
    "se", "sg", "su", "tb", "tf", "th", "ts", "tv", "tw", "ua", "ui", "uk",
    "uv", "ux", "vb", "vi", "vm", "vn", "vr", "vs", "xr",
}

# Curated modern tech, brand, developer, and Taiwan everyday English terms.
# Guaranteed tier >= 6 so they are recognized reliably as English words.
EXTRA_TIER6 = """
# AI / ML / Data
ai gpt chatgpt claude gemini deepseek llama qwen grok opus sonnet haiku copilot cursor
openai anthropic mistral perplexity huggingface colab kaggle arxiv bibtex latex
llm vlm rag lora qlora rlhf onnx cuda rocm pytorch tensorflow keras sklearn numpy scipy
pandas matplotlib jupyter conda pip venv uv poetry ruff mypy pytest
tokenizer embedding embeddings transformer transformers finetune pretrain distill
quantize gguf safetensors benchmark benchmarks dataset datasets mlops devops

# Programming languages, frameworks & tools
rust rustup cargo crate crates clippy rustfmt tokio serde wasm
python golang typescript javascript csharp cpp dotnet llvm clang gcc msvc cmake ninja
node nodejs npm pnpm yarn bun deno react nextjs nuxt vue svelte angular remix astro
tailwind webpack vite esbuild rollup babel eslint prettier jest vitest playwright cypress
graphql grpc protobuf openapi swagger
postgres postgresql mysql mariadb sqlite redis mongodb dynamodb firestore elastic elasticsearch
kafka rabbitmq celery nginx caddy traefik haproxy envoy
docker dockerfile podman kubernetes helm terraform ansible vagrant
cloudflare vercel netlify supabase firebase heroku digitalocean linode
github gitlab bitbucket gitignore gitops
vscode jetbrains intellij pycharm webstorm goland clion rider neovim vim emacs tmux
zsh bash fish powershell pwsh cmd wsl ubuntu debian fedora arch manjaro nixos alpine
linux windows win macos ios ipados watchos tvos android
html css scss sass json yaml yml toml xml csv tsv ini env sql nosql regex markdown mermaid
oauth jwt cors csrf xss ddos cdn dns vpn ssh ssl tls http https tcp udp ipv
sdk api cli gui tui ui ux vm ide orm dom spa ssr pwa seo cms crm erp saas paas iaas
localhost hostname username filename pathname codebase workflow workflows
frontend backend fullstack monorepo microservice microservices serverless
container containers webhook webhooks websocket websockets endpoint endpoints
payload payloaded payloads middleware firmware hardware software malware ransomware
spyware freeware shareware courseware

# Hardware, brands & consumer tech
apple iphone ipad ipod imac macbook airpods airtag magsafe applepay icloud
google gmail chrome chromebook android pixel youtube googlepay
microsoft office outlook onedrive teams azure xbox surface
nvidia amd radeon ryzen geforce rtx gtx intel core xeon
tsmc asus rog acer msi gigabyte aorus synology qnap garmin htc mediatek qualcomm
samsung galaxy sony playstation nintendo switch steam steamdeck
wifi bluetooth usb hdmi displayport thunderbolt ssd nvme hdd cpu gpu tpu npu ram vram
bios uefi oled amoled hdr fps dpi rgb srgb
pdf png jpg jpeg webp avif svg gif wav flac mkv mov zip tar gzip zstd exe dll apk dmg iso
vulkan directx opengl metal unreal unity godot blender figma canva notion obsidian

# Social, apps & Taiwan everyday English
slack discord telegram whatsapp line wechat threads instagram facebook twitter tiktok zoom
reddit dcard ptt bahamut shopee momo pchome uber ubereats foodpanda airbnb
netflix spotify disney twitch bilibili covid lockdown pandemic vaccine omicron
meme memes emoji emojis metaverse agi agentic prompt prompts
minecraft valorant genshin starrail pokemon league
paypal stripe visa mastercard jcb bitcoin ethereum crypto nft defi etf esg
kpi roi okr sop nda sla faq tldr fyi btw imo imho asap eta tbd wip lgtm
mrt hsr thsr ubike youbike easycard ipass jko jkopay linepay
taiwan taipei taichung tainan kaohsiung hsinchu taoyuan keelung hualien taitung
yilan miaoli changhua nantou yunlin chiayi pingtung penghu kinmen matsu
pinyin zhuyin bopomofo zhuin ascii unicode utf emoji

# Common compounds / tech words ending in 2-key Bopomofo syllables (-up, -ck, -al, -el, ...)
backup setup signup signin login logout popup startup mockup checkup makeup wakeup
cleanup warmup lineup syncup standup meetup rollup catchup lookup markup pickup pushup
levelup powerup speedup scaleup
rollback fallback callback feedback playback uninstall reinstall
subpixel cyberpunk paycheck overthink notebook thinkpad ultrabook handbook textbook cookbook
podcast vlog blog ebook email voicemail webmail airmail thumbnail firewall
""".split()

# Short colliding words/acronyms that should be promoted to at least tier 5
# so `english::is_short_candidate` covers all useful short English words
# without hardcoding a separate list in Rust.
PROMOTE_SHORT_TIER5 = {
    "i", "a", "no", "so", "go", "up", "yo", "sup",
    "ai", "ui", "ux", "vm", "dj", "hk", "jp", "fm", "ap", "co", "el", "al", "jo",
    "rm", "cp", "dl", "su", "ru", "mp", "au",
}


def count_to_tier(count: int) -> int:
    if count >= 5_000_000:
        return 9
    if count >= 1_000_000:
        return 8
    if count >= 200_000:
        return 7
    if count >= 50_000:
        return 6
    if count >= 10_000:
        return 5
    if count >= 3_000:
        return 4
    if count >= 1_000:
        return 3
    if count >= 300:
        return 2
    return 1


def build_trigrams(words: dict[str, int]) -> bytes:
    """Build a 27^3 (19,683-byte) quantized character trigram LM table (A3).

    Alphabet: 0 = word boundary (^/$), 1..=26 = 'a'..='z'.
    Each byte stores `clamp(round(-ln(P(c | a, b)) * 25.0), 0, 255)`.
    """
    counts3 = [0.0] * (27 * 27 * 27)
    counts2 = [0.0] * (27 * 27)
    for w, t in words.items():
        wt = float(t)
        seq = [0, 0] + [ord(c) - 96 for c in w] + [0]
        for i in range(2, len(seq)):
            a, b, c = seq[i - 2], seq[i - 1], seq[i]
            counts3[a * 729 + b * 27 + c] += wt
            counts2[a * 27 + b] += wt

    alpha = 0.5
    table = bytearray(27 * 27 * 27)
    for a in range(27):
        for b in range(27):
            denom = counts2[a * 27 + b] + 27.0 * alpha
            base = a * 729 + b * 27
            for c in range(27):
                p = (counts3[base + c] + alpha) / denom
                q = int(round(-math.log(p) * 25.0))
                table[base + c] = max(0, min(255, q))
    return bytes(table)


def main(path: str, out_path: str | None, trigram_path: str | None) -> None:
    words: dict[str, int] = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) != 2:
                continue
            w, cnt_s = parts
            if not re.fullmatch(r"[a-z]{1,24}", w):
                continue
            if re.search(r"(.)\1\1", w) and w not in {"aaa", "www", "zzz"}:
                continue
            if len(w) == 1 and w not in ALLOWED_1:
                continue
            if len(w) == 2 and w not in ALLOWED_2:
                continue
            cnt = int(cnt_s)
            t = count_to_tier(cnt)
            if w not in words or t > words[w]:
                words[w] = t

    for raw in EXTRA_TIER6:
        w = raw.strip().lower()
        if not w or w.startswith("#") or not re.fullmatch(r"[a-z]{1,24}", w):
            continue
        if len(w) == 1 and w not in ALLOWED_1:
            continue
        if len(w) == 2 and w not in ALLOWED_2:
            continue
        words[w] = max(words.get(w, 0), 6)

    for w in PROMOTE_SHORT_TIER5:
        words[w] = max(words.get(w, 0), 5)

    lines = "".join(f"{w} {words[w]}\n" for w in sorted(words))
    if out_path:
        with open(out_path, "w", encoding="ascii", newline="\n") as out:
            out.write(lines)
    else:
        sys.stdout.write(lines)

    if trigram_path:
        with open(trigram_path, "wb") as out:
            out.write(build_trigrams(words))


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3, 4):
        sys.exit("Usage: build_english_lexicon.py <en_50k.txt> [out.txt] [trigrams.bin]")
    main(
        sys.argv[1],
        sys.argv[2] if len(sys.argv) >= 3 else None,
        sys.argv[3] if len(sys.argv) >= 4 else None,
    )
