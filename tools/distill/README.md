# 小型字級神經網路蒸餾實驗（RTX 3050 Ti 4 GB VRAM 版）

目標：以 `ckiplab/gpt2-base-chinese`（102M、473 MB fp32）為老師，蒸餾出 **~10M 參數、~10 MB int8（`.zlm`）** 的字級 Causal Transformer，供純 Rust `mmap` 推論引擎使用。

> 現行的 `joint-s30` 用 `--preset s30`、30,000 步，資料為 `shards-v3`、`mrt-v3`（含前文與短句），見 [LEAK_SCAN.md](../../docs/LEAK_SCAN.md) 與 [BASELINE.md](../../docs/BASELINE.md)。下列步驟是當初 10 MB `base` 的指令，流程相同。

## 規格與資源預算（RTX 3050 Ti 4 GB）

| Preset | 層數 / 維度 / 頭數 / FFN | 參數量 | `.zlm` int8 大小 | 訓練尖峰 VRAM（online GPT2 FP16） |
|---|---|---|---|---|
| `tiny` | 4L / d=256 / 4H / ff=704 | ~5.1M | ~5.2 MB | ~1.0 GB |
| `base`（0.15–0.21.8） | 6L / d=320 / 5H / ff=896 | ~10.0M | ~10.1 MB | ~1.3 GB |
| `medium` | 6L / d=384 / 6H / ff=1024 | ~13.5M | ~13.6 MB | ~1.6 GB |
| **`s30`（現行，0.22.0 起）** | **8L / d=512 / 8H / ff=1408** | **~29.5M** | **29.7 MB** | 未記錄（在桌機 RX 6600 8 GB 訓練） |

- 詞表從 BERT 的 21,128 精簡為 **7,424**（完整涵蓋 CKIP GPT2 全部 7,322 個繁中單字＋常用標點＋保留特殊符號，論壇測試集字覆蓋率 99.93%–99.97%），且每個字與老師模型 **1:1 對齊**。
- 採用 **分塊 KL Loss（每次 512 token）＋FP16 老師推論＋梯度累積**，確保 4 GB VRAM 絕不 OOM。

---

## 一、筆電環境安裝（Python 3.11 / 3.12 建議）

> 注意：PyTorch CUDA wheel 建議用 Python 3.11 或 3.12（若系統為 3.14，請另建 3.12 venv）。

```bash
pip install torch --index-url https://download.pytorch.org/whl/cu124
pip install transformers huggingface_hub datasets numpy opencc-python-reimplemented
```

---

## 二、準備詞表與無洩漏訓練語料

### 1. 產生精簡字級詞表（7,424 tokens）

```bash
python tools/distill/build_vocab.py --out data/distill/vocab.tsv
```
（若本機已安裝 Zhuin，會自動讀取 `rerank_vocab.txt`；否則自動從 Hugging Face 下載 `ckiplab/gpt2-base-chinese` 的 `vocab.txt`。）

### 2. 建立訓練與驗證二進位分片（自動剔除所有測試集句子）

`prepare_data.py` 會自動讀入 `data/forum/*.tsv` 與 `data/regress/*.tsv`，比對前先做 NFKC 與「臺→台」正規化，只要語料片段**任何位置**含有長度 ≥ 4 的測試句或子句就剔除（2026-11-29 起；之前只比對完全相同的子句，嵌在長句中的測試句與 `--keep-tai` 的「臺」寫法會漏掉）。

既有資料可以用 `scan_leaks.py` 掃描（唯讀，輸出 `docs/LEAK_SCAN.md`）：

```bash
cd tools/distill
python scan_leaks.py --vocab ../../data/distill/vocab.tsv --shards ../../data/distill/shards \
    --text "../../data/distill/mrt/*_clauses.txt" --exclude "../../data/forum/*.tsv" "../../data/regress/*.tsv" --report ../../docs/LEAK_SCAN.md
```

`.zlm` 的 NumPy 參考推論與 Rust `ZlmScorer` 的分數對齊：`ZHUIN_ZLM_FAST_INT8=0 cargo run --release -p zhuin-core --example zlm_score -- <rerank 資料夾> texts.txt > rust.tsv`，再執行 `python check_zlm_parity.py --zlm <rerank.zlm> --vocab <vocab.tsv> --rust rust.tsv`。

```bash
# 方案 A（最快上手）：直接串流下載 Hugging Face 繁中論壇＋維基語料（約 6,000 萬字）
python tools/distill/prepare_data.py \
    --vocab data/distill/vocab.tsv \
    --out data/distill/shards \
    --hf-preset all \
    --max-chars 60000000

# 方案 B：若已有先前建置模型用的本地語料（如 corpus_full.txt、corpus_cc.txt）
python tools/distill/prepare_data.py \
    --vocab data/distill/vocab.tsv \
    --out data/distill/shards \
    --text data/build/corpus_full.txt data/build/corpus_cc.txt \
    --max-chars 80000000
```

---

## 三、啟動第一階段蒸餾訓練（RTX 3050 Ti）

```bash
python tools/distill/train_distill.py \
    --vocab data/distill/vocab.tsv \
    --data data/distill/shards \
    --out runs/student-base \
    --preset base \
    --steps 15000 \
    --batch-size 16 \
    --grad-accum 8 \
    --max-len 64 \
    --amp fp16 \
    --alpha 0.7 \
    --temperature 2.0
```

- 每次驗證改善時會自動儲存 `best.pt` 並匯出量化後的 `best.zlm`（約 10.1 MB）。
- 筆電若中途暫停，加上 `--resume` 即可從 `latest.pt` 續訓。
- 預估時間（RTX 3050 Ti）：`15,000` 步（有效 batch 128、約 3,500 萬～5,000 萬字）約 **1.5–3 小時**；若想先快速看趨勢，先跑 `--steps 3000`（約 20–30 分鐘）即可檢驗。
- 想做「無 GPT2 老師的純 CE 對照組」（或評估脫離 GPL-3.0 的效果），只需將 `--alpha 0.0`。

---

## 四、在論壇測試集對標 GPT2-base（Top-5 / Top-10 / Top-20）

### 1. 先用現有 Rust 引擎輸出 Top-20 候選

```bash
mkdir -p data/distill/nbest
cargo run --release -p zhuin-core --example nbest_dump -- "C:\Program Files\Zhuin\0.14.1\model" data/forum/ptt.tsv    20 > data/distill/nbest/ptt.tsv
cargo run --release -p zhuin-core --example nbest_dump -- "C:\Program Files\Zhuin\0.14.1\model" data/forum/gossip.tsv 20 > data/distill/nbest/gossip.tsv
cargo run --release -p zhuin-core --example nbest_dump -- "C:\Program Files\Zhuin\0.14.1\model" data/forum/dcard.tsv  20 > data/distill/nbest/dcard.tsv
```

### 2. 評測 PyTorch 學生模型（FP32，GPU 幾秒跑完）與量化版 `.zlm`（int8，確認量化掉點）

```bash
# GPU 快速評測（Top-5 / Top-10 / Top-20 一次掃描權重）
python tools/distill/eval_student.py \
    --vocab data/distill/vocab.tsv \
    --ckpt runs/student-base/best.pt \
    data/distill/nbest/ptt.tsv data/distill/nbest/gossip.tsv data/distill/nbest/dcard.tsv

# 驗證 int8 量化 `.zlm` 是否有掉點（純 NumPy 參考推論）
python tools/distill/eval_student.py \
    --vocab data/distill/vocab.tsv \
    --zlm runs/student-base/best.zlm \
    --nbests 5,10 \
    data/distill/nbest/ptt.tsv data/distill/nbest/gossip.tsv data/distill/nbest/dcard.tsv
```

### 驗收對照門檻（每百字選字次數，越低越好）

| 模型 | PTT | 八卦板 | Dcard | 模型體積 / 每程式私有記憶體 |
|---|---|---|---|---|
| 純 n-gram (`w=0`) | 3.16 | 3.77 | 1.90 | 0 / 0 |
| 現有 CKIP GPT2-base (Top-5) | 2.91 | 3.43 | 1.66 | 473 MB / ~500 MB |
| **階段一目標（10M int8）** | **≤ 2.92** | **≤ 3.45** | **≤ 1.67** | **~10 MB / ~1 MB (mmap)** |

達標後即可：(1) 在 `crates/zhuin-core` 實作純 Rust `mmap` `ZLM1` int8 推論器（含前綴共用 KV cache）直接接上 `Rescore` trait；(2) 執行下方**階段二：零外部 LLM 判別式同音對比微調（MRT）**進一步降低選字次數。

---

## 五、階段二：判別式同音對比微調（Minimum Risk Training，零外部 LLM）

針對剩餘錯誤中佔近一半（~47%）的「Top-5 內同音混淆」問題，直接用無洩漏訓練語料的標準答案與 Zhuin 自家 n-gram 引擎產生的 Top-8 硬負樣本做 **Minimum Risk Training（MRT）**，端到端優化 `n-gram + w·ZLM1` 的期望選字次數，並以凍結的階段一模型作為 KL 信任域錨點（防止遺忘、維持 log-prob 校準）。完全不依賴任何外部大型 LLM（100% 合規、RTX 3050 Ti 尖峰 VRAM < 600 MB、約 15–25 分鐘完成）。

### 1. 從已建好的無洩漏分片匯出純漢字子句

```bash
python tools/distill/export_shards_text.py \
    --vocab data/distill/vocab.tsv \
    --shards data/distill/shards \
    --out-train data/distill/mrt/train_clauses.txt \
    --out-val data/distill/mrt/val_clauses.txt \
    --max-train 600000 --max-val 15000
```

### 2. 用 Rust `mrt_dump` 多執行緒挖掘真實 Top-8 同音硬負樣本

（`mrt_dump` 使用 `model.bin` 本身的台灣辭典斷詞標注讀音，並自動剔除標準答案未落在 Top-8 內的多音字雜訊句；保留 100% 的 n-gram 錯句＋25% 隨機抽樣的易句以維持校準。）

```bash
cargo run --release -p zhuin-core --example mrt_dump -- \
    "C:\Program Files\Zhuin\0.15.0\model" \
    data/distill/mrt/train_clauses.txt \
    data/distill/mrt/mrt_train.tsv \
    --nbest 8 --max-groups 200000 --easy-keep 0.25

cargo run --release -p zhuin-core --example mrt_dump -- \
    "C:\Program Files\Zhuin\0.15.0\model" \
    data/distill/mrt/val_clauses.txt \
    data/distill/mrt/mrt_val.tsv \
    --nbest 8 --max-groups 6000 --easy-keep 1.0
```
*(註：若本機安裝的是 `0.14.1` 或使用 `build\model-0.15.0`，將模型路徑替換為含有 `model.bin` 的資料夾即可。)*

### 2b. 聊天用的補充樣本：2–3 字短句與不相關的前文

分片最短 4 字，所以短句（好喔、在嗎）由 `make_mrt_extra.py` 從原始論壇資料取：只取前後都是斷句的完整短句，出現 10 次以上，重複約 √次數 次。**短句要用 `--easy-keep 1`**：同音短句（常用／罕用）都是正解，丟掉簡單句會讓罕用的壓過常用的。不相關的前文取自別篇文章，一半只留一個子句、一半去掉句尾標點，像聊天的上一則訊息。

```bash
python tools/distill/make_mrt_extra.py --hf-dir data/distill/hf --mrt-dir data/distill/mrt-v3
# 各再以 --toneless 產生一份 *_toneless.tsv；val 的 --max-groups 為 2000／3000，unrelated 的 val 加 --easy-keep 1
mrt_dump <模型資料夾> data/distill/mrt-v3/train_short.txt     data/distill/mrt-v3/train_short.tsv     --min-len 2 --easy-keep 1 --max-groups 30000
mrt_dump <模型資料夾> data/distill/mrt-v3/train_unrelated.txt data/distill/mrt-v3/train_unrelated.tsv --max-groups 40000
```

`train_mrt.py` 的 `--train`、`--val`、`--train-toneless`、`--val-toneless` 都可以接多個檔案（各檔的組別編號各自從 0 開始，不要自己串接），驗證時另外列出每個檔案的每百字選字次數（`[val files]`），用來確認無前文的 `val_clauses` 沒有退步。

### 3. 在 RTX 3050 Ti 執行階段二 MRT 微調

```bash
python tools/distill/train_mrt.py \
    --vocab data/distill/vocab.tsv \
    --init runs/student-base/best.pt \
    --train data/distill/mrt/mrt_train.tsv \
    --val data/distill/mrt/mrt_val.tsv \
    --out runs/student-mrt \
    --weight 0.55 \
    --kl-anchor 0.05 \
    --ce-weight 0.02 \
    --batch-groups 8 --grad-accum 8 \
    --epochs 3 --lr 1.5e-4 --amp fp16
```

### 4. 以原封不動的論壇集與回歸集做端到端驗收

將 `data/distill/vocab.tsv` 複製一份到 `runs/student-mrt/vocab.tsv` 後，直接跑純 Rust `ZLM1` 評測：

```powershell
Copy-Item data\distill\vocab.tsv runs\student-mrt\vocab.tsv
foreach ($t in 'colloquial','own_tone','net_terms') {
  .\target\release\zhuin.exe eval --model build\model-0.15.0 --test "data\regress\$t.tsv" --tai --rerank runs\student-mrt
}
foreach ($t in 'ptt','gossip','dcard') {
  .\target\release\zhuin.exe eval --model build\model-0.15.0 --test "data\forum\$t.tsv" --tai --rerank runs\student-mrt
}
```
