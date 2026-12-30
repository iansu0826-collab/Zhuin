# 小型字級神經網路蒸餾實驗與純 Rust `ZLM1` 推論引擎實作報告

> **歷史紀錄，適用 0.15.0–0.15.1（10 MB 模型）。** 0.22.0 起的模型是 30 MB 的 `joint-s30`，見 [BASELINE.md](BASELINE.md) 與 [LEAK_SCAN.md](LEAK_SCAN.md)。

本文件彙整依據 [`tools/distill/README.md`](../tools/distill/README.md) 執行之第一階段知識蒸餾實驗結果、資料與訓練設定、論壇測試集對標數據，以及純 Rust `mmap` `ZLM1` int8 推論引擎之實作與效能驗收。

---

## 一、核心結論（驗收對照）

以 `ckiplab/gpt2-base-chinese`（102M 參數、473 MB ONNX）為老師，於 RTX 3050 Ti Laptop GPU（4 GB VRAM）蒸餾出 **9.998M 參數、10.12 MB int8（`ZLM1`）** 的 6 層字級 Llama 風格 Causal Transformer，並以純 Rust `memmap2` 推論引擎（含前綴樹共用 KV cache 與 AVX2+FMA 加速）端到端接上 `zhuin-core` `Rescore` trait。

### 每百字選字次數（越低越好，Top-5 重排）

| 模型 / 評測方式 | PTT | 八卦板 | Dcard | 模型體積 | 每程式私有記憶體 | 載入時間 |
|---|---:|---:|---:|---|---|---|
| 純 n-gram (`w=0`) | 3.16 | 3.77 | 1.90 | 0 | 0 | 0 |
| 現有 CKIP GPT2-base（ONNX, Top-5） | 2.91 | 3.43 | 1.66 | 473 MB | ~500 MB | ~800 ms |
| **階段一目標（10M int8）** | **≤ 2.92** | **≤ 3.45** | **≤ 1.67** | **~10 MB** | **~1 MB (mmap)** | — |
| 階段一 `best.pt` FP32（`eval_student.py`, `w=0.60`） | 2.85 | 3.37 | 1.59 | 40 MB | — | — |
| 階段一 `ZLM1` int8（`zhuin eval --tai`, `w=0.60`） | 2.88 | 3.37 | 1.62 | 10.12 MB | < 1 MB (mmap) | ~1–2 ms |
| 階段二 MRT `best.pt` FP32（`eval_student.py`, `w=0.40`） | 2.75 | 3.00 | 1.62 | 40 MB | — | — |
| 階段二 MRT `ZLM1` int8（`f32×i8`, `w=0.40`） | 2.74 | 2.99 | 1.62 | 10.12 MB | < 1 MB (mmap) | ~1–2 ms |
| 階段二 MRT `ZLM1` int8（`f32×i8`, `w=0.50`） | 2.73 | 2.97 | 1.63 | 10.12 MB | < 1 MB (mmap) | ~1–2 ms |
| **階段二 MRT `ZLM1` int8（預設 `i8×i8`, `w=0.55`）** | **2.73** | **3.00** | **1.61** | **10.12 MB** | **~1.6 MB (mmap)** | **~0.9 ms** |

- **階段一與階段二全面大幅超越老師模型**：僅 10.12 MB 的階段二 MRT int8 模型在 `ZLM1` 現行預設權重 `w=0.55`（預設 AVX2 `i8×i8` 核心，0.15.1 發佈組態）下即達成 **PTT 2.73**（較 GPT2-base 降 0.18、較純 n-gram 降 0.43）、**八卦板 3.00**（較 GPT2-base 驟降 0.43、較純 n-gram 降 0.77）、**Dcard 1.61**（較 GPT2-base 降 0.05），三集總和最低且 int8 量化幾乎零掉點。
- **資源壓縮倍率**：磁碟體積縮小 **46.8 倍**（473 MB → 10.12 MB）、載入速度提升 **> 400 倍**（~800 ms → 1–2 ms），且完全移除 `onnxruntime.dll` 外部依賴並原生支援 32/64 位元 Windows。

---

## 二、實驗環境與硬體

- **GPU**：NVIDIA GeForce RTX 3050 Ti Laptop GPU（4,096 MiB VRAM，35 W TDP）
- **Python 虛擬環境**：`.venv-distill`（Python 3.12.10）
- **主要套件**：`torch 2.6.0+cu124`、`transformers 5.24.1`、`datasets 5.2.0`、`huggingface_hub 2.4.0`、`numpy 2.5.5`、`opencc-python-reimplemented 0.1.7`

---

## 三、詞表與無洩漏語料建置

### 1. 精簡字級詞表（`data/distill/vocab.tsv`）
- 由本機安裝之 `C:\Program Files\Zhuin\0.14.1\model\rerank\rerank_vocab.txt`（21,128 tokens）抽取。
- 共 **7,424 tokens**（含 **7,322 個繁中單字**、常用標點、特殊符號 `[PAD]`/`[BOS]`/`[UNK]`/`[EN]`/`[NUM]` 與對齊至 64 倍數的 `[RSV*]`），每個繁中字與老師詞表維持 1:1 映射。

### 2. 訓練與驗證分片（`data/distill/shards`）
- 自動排除 `data/forum/*.tsv` 與 `data/regress/*.tsv` 全部 **6,071 筆評估句子**（精確比對與子句比對），確保零資料洩漏。
  - **2026-11-29 更正**：這個比對會漏掉「嵌在較長、無標點子句中的測試句」與 `--keep-tai` 時的「臺」寫法，已修正（見 [REGRESSION_REPORT.md](REGRESSION_REPORT.md) P1-1）；用舊過濾器產生的既有分片掃描結果見 [LEAK_SCAN.md](LEAK_SCAN.md)：`shards/train` 含 899 句（15%）完整論壇測試句（≥7 字 191 句），驗證集 `shards/val` 110 句、MRT `val_clauses.txt` 62 句，**本報告與 BASELINE 中 0.15–0.21.1 的 `ZLM1` 論壇集分數都應視為偏樂觀**。已用修正後的過濾器重建 `shards-v2` 並重訓出無洩漏的 `joint-v3`（0.21.2 起使用），新基準 PTT 2.73 / 八卦 3.00 / Dcard 1.64，見 [BASELINE.md](BASELINE.md) 0.21.2 節。
- 串流四個繁中資料來源（以 `--hf-preset all --max-chars 80000000` 建置，維基百科經 OpenCC `s2twp` 轉為台灣正體）：
  1. `yuhuanstudio/PTT-pretrain-zhtw`（~4,980 萬 tokens）
  2. `Riyuechang/PTT-Corpus-100K_Gossiping-1400-39400`（~100 萬 tokens）
  3. `iddle/dcard_conversations`（~110 萬 tokens）
  4. `wikimedia/wikipedia` (`20231101.zh`, ~2,800 萬 tokens）
- **產出規模**：
  - 訓練集：**6,817,174 筆樣本**、**80,000,057 tokens**（`train.bin` 160.0 MB）
  - 驗證集：**80,874 筆樣本**、**949,509 tokens**（`val.bin` 1.9 MB，雜湊切分比例 3/256 ≈ 1.17%）

### 3. 實作過程中修正之腳本問題
- **`tools/distill/prepare_data.py`**：
  - 修正驗證集切分條件由 `h[0] == 0 and h[1] < 3`（實際僅 0.0046%、269 筆）改為 `h[0] < 3`（實際約 1.17%、80,874 筆）。
  - 補上 Hugging Face 資料集實際欄位名稱：Gossiping 資料集加入 `question`/`answer`，Dcard 資料集加入 `instruction`/`input`/`output`（原欄位清單無法匹配導致兩者為 0 筆）。
- **`tools/distill/train_distill.py`**：
  - 將 `ShardDataset` 改為 worker 延遲開啟 `np.memmap`，並將 `PadCollate` 改為頂層類別搭配 `persistent_workers`，修復 Windows `spawn` 多進程 `DataLoader` 無法 pickle 閉包與 memmap 的問題。
  - 驗證子集改採均勻等距抽樣（strided `Subset`），避免因語料串接順序而僅驗證單一來源。

---

## 四、第一階段蒸餾訓練紀錄

### 模型架構與超參數（`base` 預設）
- **架構**：6 層、$d_{\text{model}} = 320$、5 heads（$d_{\text{head}} = 64$）、SwiGLU $d_{\text{ff}} = 896$、Pre-norm RMSNorm、RoPE（$\theta = 10000$）、權重共享 `tok_emb` / `lm_head`、無 linear bias，共 **9,998,400 參數**。
- **訓練參數**：`steps=15000`、`batch_size=16`、`grad_accum=8`（有效 batch 128）、`max_len=64`、`amp=fp16`、`alpha=0.7`、`temperature=2.0`、`lr=1.2e-3 -> 1.0e-4`（cosine + 500 步 warmup）。
- **硬體資源**：平均吞吐量約 **2,850–2,950 tok/s**，尖峰 VRAM 穩定於 **697 MB**（僅佔 4 GB VRAM 的 17%），總訓練耗時約 **2 小時 1 分鐘**。

### 訓練收斂曲線摘要

| Step | LR | Train CE | Train KL | Val CE | Val PPL | 備註 |
|---:|---:|---:|---:|---:|---:|---|
| 500 | `1.20e-03` | 5.3924 | 1.4608 | 5.3220 | 204.80 | 首次匯出 `best.zlm` (10.12 MB) |
| 1,000 | `1.20e-03` | 5.0796 | 1.0847 | 5.0175 | 151.04 | NEW BEST |
| 1,500 | `1.19e-03` | 4.9181 | 0.9472 | 4.8917 | 133.19 | NEW BEST |
| 2,000 | `1.17e-03` | 4.8539 | 0.8513 | 4.8148 | 123.33 | NEW BEST |
| 12,000 | `2.12e-04` | 4.4169 | 0.4635 | 4.3740 | 79.36 | NEW BEST |
| 13,000 | `1.51e-04` | 4.4098 | 0.4513 | 4.3602 | 78.27 | NEW BEST |
| 14,000 | `1.13e-04` | 4.3936 | 0.4382 | 4.3445 | 77.05 | NEW BEST |
| **15,000** | **`1.00e-04`** | **4.3810** | **0.4426** | **4.3395** | **76.67** | **最終最佳 `best.pt` / `best.zlm`** |

---

## 五、詳細評測數據

### 1. PyTorch FP32 權重掃描（`eval_student.py --ckpt runs/student-base/best.pt`，119,702 筆唯一候選，GPU 耗時 30.54s）

#### Top-5 重排（每百字選字次數 / 句 Top-1 準確率）

| `w` | PTT | 八卦板 | Dcard |
|---:|---:|---:|---:|
| 0.00（純 n-gram） | 3.16 (76.25%) | 3.77 (74.80%) | 1.90 (83.30%) |
| 0.20 | 3.00 (77.45%) | 3.44 (76.85%) | 1.67 (85.25%) |
| 0.30 | 2.91 (77.95%) | 3.41 (77.10%) | 1.63 (85.50%) |
| 0.40 | 2.93 (77.70%) | 3.37 (77.25%) | 1.61 (85.75%) |
| **0.50** | **2.88 (78.05%)** | **3.36 (77.40%)** | **1.57 (86.10%)** |
| **0.60** | **2.85 (78.25%)** | **3.37 (77.20%)** | **1.59 (85.90%)** |
| 0.80 | 2.86 (78.20%) | 3.41 (77.05%) | 1.62 (85.65%) |
| 1.00 | 2.89 (78.20%) | 3.39 (77.20%) | 1.67 (85.25%) |

#### Top-10 / Top-20 最佳點（`w=0.50–0.60`）
- **Top-10**：`w=0.50` 為 PTT **2.88** (78.15%) / 八卦板 **3.36** (77.40%) / Dcard **1.56** (86.15%)；`w=0.60` 為 PTT **2.85** (78.30%) / 八卦板 **3.37** (77.25%) / Dcard **1.59** (85.95%)。
- **Top-20**：`w=0.50` 為 PTT **2.88** (78.15%) / 八卦板 **3.37** (77.35%) / Dcard **1.56** (86.15%)；與 Top-5 幾乎一致，確認線上僅需重排 Top-5 候選即可。

### 2. 純 Rust `ZLM1` int8 端到端評測（`zhuin eval --tai --rerank runs/student-base --rerank-nbest 5`）

| 權重 `w` | 資料集 | 句數 / 字數 | 句準確率 Top-1 | 句準確率 Top-5 | 字準確率 | 每百字選字次數 |
|---:|---|---:|---:|---:|---:|---:|
| 0.40 | PTT | 2,000 / 17,662 | 77.65% | 89.95% | 96.51% | 2.95 |
| 0.40 | 八卦板 | 2,000 / 15,320 | 77.10% | 89.30% | 95.82% | 3.39 |
| 0.40 | Dcard | 2,000 / 19,185 | 85.50% | 93.10% | 97.98% | 1.64 |
| **0.50** | **PTT** | 2,000 / 17,662 | **77.90%** | 89.95% | **96.55%** | **2.92** |
| **0.50** | **八卦板** | 2,000 / 15,320 | **77.45%** | 89.30% | **95.84%** | **3.35** |
| **0.50** | **Dcard** | 2,000 / 19,185 | **85.90%** | 93.10% | **98.04%** | **1.59** |
| **0.60** | **PTT** | 2,000 / 17,662 | **78.15%** | 89.95% | **96.60%** | **2.88** |
| **0.60** | **八卦板** | 2,000 / 15,320 | **77.20%** | 89.30% | **95.80%** | **3.37** |
| **0.60** | **Dcard** | 2,000 / 19,185 | **85.70%** | 93.10% | **97.99%** | **1.62** |

---

## 六、純 Rust `ZLM1` int8 推論引擎實作與效能

### 1. 架構與程式碼異動
- **`crates/zhuin-core/src/zlm.rs`**（新增）：
  - 直接以 `memmap2::Mmap` 零複製對映 64-byte 對齊之 `ZLM1` int8 權重矩陣，僅將極小的 1D scale / RMSNorm 向量（~65 KB）載入私有記憶體。
  - **前綴樹 DFS 共用 KV cache**：將 Top-N 候選建構成前綴樹，單次深度優先走訪共用堆疊式 KV cache，候選共用前綴僅計算一次 Transformer 與 `lm_head`，且葉節點無需計算 `lm_head`。
  - **AVX2 + FMA 4-row 向量化 `qlinear`**：以 runtime feature detection 啟用，每次載入輸入向量同時計算 4 列 int8×f32 內積，其他平台自動回退純 Rust 標量實作。
  - 實作 `crate::rerank::Rescore` trait，免除 `ort` / `onnxruntime.dll` 依賴。
- **`crates/zhuin-core/src/lib.rs`**：匯出 `pub mod zlm;`。
- **`crates/zhuin-cli/src/main.rs`**：`--rerank <dir>` 優先偵測 `rerank.zlm` / `best.zlm` 載入 `ZlmScorer`（無須 `--features rerank`），否則回退既有 ONNX 流程。
- **`crates/zhuin-ffi/src/lib.rs`**：`start_rerank` 優先於背景執行緒載入 `<model>/rerank/rerank.zlm`（同時支援 32/64 位元 Windows），無則回退既有 64 位元 ONNX 載入。
- **`crates/zhuin-core/examples/zlm_bench.rs`**（新增）：載入時間、數值一致性與句長分層延遲基準測試工具。

### 2. 數值一致性驗證（FP32 vs Python NumPy int8 vs Rust `ZLM1` int8）

| 測試句 | PyTorch FP32 (`best.pt`) | Python NumPy (`best.zlm`) | Rust `ZLM1` (`best.zlm`) | Rust vs NumPy 誤差 |
|---|---:|---:|---:|---:|
| 今天天氣真好 | -21.5091 | -21.6616 | -21.661558 | `< 0.00005` |
| 台北的天氣不錯 | -23.3152 | -23.3912 | -23.391181 | `< 0.00005` |
| 結社泳裝黑貓姐 | -52.0890 | -52.5784 | -52.578360 | `< 0.00005` |

### 3. 單執行緒 CPU 推論延遲（`zlm_bench`，`ptt.tsv` 前 200 句）
- **模型載入（`mmap`）**：**1.25 ms**
- **純 n-gram**：mean `5.03 ms` / p50 `4.03 ms` / p95 `10.79 ms`（≤8 字 `2.65 ms`、9–14 字 `5.94 ms`、15+ 字 `9.30 ms`）
- **n-gram + `ZLM1` int8（冷快取，單執行緒）**：mean `26.60 ms` / p50 `25.71 ms` / p95 `46.17 ms`（≤8 字 `16.93 ms`、9–14 字 `31.16 ms`、15+ 字 `40.29 ms`）
- **n-gram + `ZLM1` int8（快取命中）**：mean `4.47 ms` / p50 `3.72 ms` / p95 `9.44 ms`
- **自動化測試**：`cargo test --workspace` 全數通過（125 passed, 0 failed）。

---

## 七、階段二：判別式同音對比微調（MRT，零外部 LLM）

### 1. 新增工具與資料管線
- **`tools/distill/export_shards_text.py`**：從無洩漏分片均勻隨機抽樣並去重匯出純漢字子句（長度 4–24 字），產出 `train_clauses.txt`（600,000 筆）與 `val_clauses.txt`（15,000 筆）。
- **`crates/zhuin-core/examples/mrt_dump.rs`**：以 16 執行緒載入 `C:\Program Files\Zhuin\0.15.0\model\model.bin`，透過台灣辭典 DP 最大似然斷詞標注讀音、執行 Top-8 beam search 並自動過濾標準答案未落於 Top-8 的多音字雜訊句：
  - `data/distill/mrt/mrt_train.tsv`：**200,000 組**（硬錯句 90,843 組 + 25% 校準易句 109,157 組；剔除 OOV 314 筆、未入 Top-8 62,553 筆；耗時 319.6 秒）。
  - `data/distill/mrt/mrt_val.tsv`：**6,000 組**（自然分布：硬錯句 1,034 組 + 易句 4,966 組；耗時 4.1 秒）。
- **`tools/distill/train_mrt.py`**：以凍結的階段一模型作為 KL 信任域錨點，端到端最小化 `S(c) = ngram(c) + w * logP(c)` 下的期望選字次數（Minimum Risk Training）：
  - 超參數：`weight=0.55`、`kl-anchor=0.05`、`ce-weight=0.02`、`batch-groups=8`、`grad-accum=8`（有效 batch 64 組）、`epochs=3`（9,375 步）、`lr=1.5e-4 -> 1.5e-5`、`amp=fp16`。
  - 資源佔用：尖峰 VRAM **695 MB**，吞吐量約 **132 grp/s**，總訓練時間約 **75 分鐘**。

### 2. MRT 驗證收斂曲線（`mrt_val.tsv`，6,000 組）

| Epoch / Step | Train MRT | Train KL | Train CE | Val 選字/百字 | Val Top-1 | Val Risk | 備註 |
|---|---:|---:|---:|---:|---:|---:|---|
| Init (Stage-1) | — | — | — | 1.368 | 87.55% | 0.1533 | 階段一起點 |
| Ep 1 / 500 | 0.2899 | 0.0967 | 4.5351 | 1.265 | 88.45% | 0.1391 | NEW BEST |
| Ep 1 / 1,000 | 0.2769 | 0.1935 | 4.6178 | 1.201 | 88.95% | 0.1333 | NEW BEST |
| Ep 1 / 1,500 | 0.2740 | 0.2362 | 4.6472 | 1.172 | 89.25% | 0.1299 | NEW BEST |
| Ep 1 / 3,000 | 0.2641 | 0.2627 | 4.6494 | 1.170 | 89.32% | 0.1278 | NEW BEST |
| **Ep 2 / 4,000** | **0.1974** | **0.2838** | **4.5870** | **1.166** | **89.37%** | **0.1276** | **最終最佳 `best.pt` / `best.zlm`** |
| Ep 3 / 7,500 | 0.1533 | 0.2851 | 4.5313 | 1.168 | 89.32% | 0.1274 | — |
| Ep 3 / 9,375 | 0.1517 | 0.2796 | 4.4912 | 1.184 | 89.20% | 0.1277 | 訓練結束 |

### 3. 階段二回歸集與論壇集端到端驗收（`zhuin eval --tai`，純 Rust `ZLM1` int8）

#### 回歸測試集（`data/regress/*.tsv`）

| 測試集 | 句數 / 字數 | 純 n-gram | 階段一 (`w=0.55`) | 階段二 MRT (`w=0.40` / `0.55`) | 備註 |
|---|---:|---:|---:|---:|---|
| `colloquial.tsv` | 26 / 168 | 100.00% (0.00) | 100.00% (0.00) | 96.15% (0.60) | 僅 1 字差異：「好**啊**沒問題」→「好**阿**沒問題」 |
| `own_tone.tsv` | 26 / 118 | 100.00% (0.00) | 100.00% (0.00) | **100.00% (0.00)** | 全對 |
| `net_terms.tsv` | 22 / 147 | 100.00% (0.00) | 100.00% (0.00) | **100.00% (0.00)** | 全對 |

#### 論壇測試集（`data/forum/*.tsv`，Top-5）

| 權重 `w` | 資料集 | 句準確率 Top-1 | 句準確率 Top-5 | 字準確率 | 每百字選字次數 | 較階段一變化 |
|---:|---|---:|---:|---:|---:|---:|
| 0.40 | PTT | 79.30% | 89.95% | 96.76% | 2.74 | -0.14 |
| 0.40 | 八卦板 | 79.75% | 89.30% | 96.34% | 2.99 | -0.38 |
| 0.40 | Dcard | 85.60% | 93.10% | 98.02% | 1.62 | 0.00 |
| 0.50 | PTT | 79.30% | 89.95% | 96.76% | 2.73 | -0.15 |
| 0.50 | 八卦板 | 79.85% | 89.30% | 96.36% | 2.97 | -0.40 |
| 0.50 | Dcard | 85.55% | 93.10% | 98.02% | 1.63 | +0.01 |
| **0.55（`ZLM1` 預設，AVX2 `i8×i8`）** | **PTT** | **79.30%** | 89.95% | **96.76%** | **2.73** | **-0.17** |
| **0.55（`ZLM1` 預設，AVX2 `i8×i8`）** | **八卦板** | **79.70%** | 89.30% | **96.31%** | **3.00** | **-0.34** |
| **0.55（`ZLM1` 預設，AVX2 `i8×i8`）** | **Dcard** | **85.70%** | 93.10% | **98.04%** | **1.61** | +0.01 |
| 0.60 | PTT | 79.25% | 89.95% | 96.74% | 2.74 | -0.14 |
| 0.60 | 八卦板 | 79.80% | 89.30% | 96.32% | 3.00 | -0.37 |
| 0.60 | Dcard | 85.75% | 93.10% | 98.05% | 1.61 | -0.01 |

> `ZLM1` 引擎現行預設權重為 `ZLM_DEFAULT_WEIGHT = 0.55`，在預設 AVX2 `i8×i8` 推論核心下三集總和最低（`2.73 + 3.00 + 1.61 = 7.34`），且載入 `0.93 ms`、逐鍵增量延遲 p50 `4.34 ms`（`zlm_bench --fast-int8`）；在 PyTorch FP32（`eval_student.py`）下 Top-10 更可達 PTT `2.74` / 八卦板 `2.98` / Dcard `1.59`（`w=0.40`）。

---

## 八、產出檔案與部署方式

- **訓練與模型產物**：
  - `data/distill/vocab.tsv`（7,424 tokens 詞表）
  - `data/distill/shards/{train,val}.{bin,idx}`（階段一無洩漏訓練與驗證分片）
  - `data/distill/mrt/{train_clauses,val_clauses}.txt`、`mrt_{train,val}.tsv`（階段二 MRT 硬負樣本）
  - `runs/student-base/{best.pt,best.zlm}`（階段一 10.12 MB 模型）
  - `runs/student-mrt/{best.pt,best.zlm,vocab.tsv}`（**階段二 MRT 10.12 MB 推薦模型，已打包於 `v0.15.1`**）
- **本機部署至 Zhuin 模型目錄**：
  - 將 `runs/student-mrt/best.zlm` 複製為 `<model_dir>/rerank/rerank.zlm`，並將 `data/distill/vocab.tsv` 複製為 `<model_dir>/rerank/vocab.tsv`（直接沿用預設重排權重 `w=0.55` 即可發揮最佳效果）。
- **重現評測指令**：
  ```bash
  cargo run --release -p zhuin-cli -- eval --model "C:\Program Files\Zhuin\0.15.0\model" --test data/forum/ptt.tsv --tai --rerank runs/student-mrt
  cargo run --release -p zhuin-core --example zlm_bench -- "C:\Program Files\Zhuin\0.15.0\model" runs/student-mrt/best.zlm runs/student-mrt/vocab.tsv data/forum/ptt.tsv
  ```
