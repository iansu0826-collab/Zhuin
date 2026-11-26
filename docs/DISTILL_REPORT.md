# 小型字級神經網路蒸餾實驗與純 Rust `ZLM1` 推論引擎實作報告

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
| 學生模型 `best.pt` FP32（`eval_student.py`, `w=0.50`） | **2.88** | **3.36** | **1.57** | 40 MB | — | — |
| 學生模型 `best.pt` FP32（`eval_student.py`, `w=0.60`） | **2.85** | **3.37** | **1.59** | 40 MB | — | — |
| **純 Rust `ZLM1` int8（`zhuin eval --tai`, `w=0.50`）** | **2.92** | **3.35** | **1.59** | **10.12 MB** | **< 1 MB (mmap)** | **~1–2 ms** |
| **純 Rust `ZLM1` int8（`zhuin eval --tai`, `w=0.60`）** | **2.88** | **3.37** | **1.62** | **10.12 MB** | **< 1 MB (mmap)** | **~1–2 ms** |

- **目標全數達成**：10.12 MB int8 量化版在 `w=0.50–0.60` 皆低於階段一目標門檻；在 `w=0.60` 時，於 **PTT（2.88 vs 2.91）、八卦板（3.37 vs 3.43）、Dcard（1.62 vs 1.66）** 三個測試集上皆同步超越 473 MB 的老師模型。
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

## 七、產出檔案與部署方式

- **訓練與模型產物**：
  - `data/distill/vocab.tsv`（7,424 tokens 詞表）
  - `data/distill/shards/{train,val}.{bin,idx}`（無洩漏訓練與驗證分片）
  - `runs/student-base/best.pt`（PyTorch FP32 權重）
  - `runs/student-base/best.zlm`（10.12 MB `ZLM1` int8 量化模型）
- **本機部署至 Zhuin 模型目錄**：
  - 將 `runs/student-base/best.zlm` 複製為 `<model_dir>/rerank/rerank.zlm`，並將 `data/distill/vocab.tsv` 複製為 `<model_dir>/rerank/vocab.tsv`（建議重排權重 `w=0.50–0.60`）。
- **重現評測指令**：
  ```bash
  cargo run --release -p zhuin-cli -- eval --model "C:\Program Files\Zhuin\0.14.1\model" --test data/forum/ptt.tsv --tai --rerank runs/student-base --rerank-weight 0.6 --rerank-nbest 5
  cargo run --release -p zhuin-core --example zlm_bench -- "C:\Program Files\Zhuin\0.14.1\model" runs/student-base/best.zlm runs/student-base/vocab.tsv data/forum/ptt.tsv
  ```
