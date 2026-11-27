# Phase 2 筆電端執行手冊（RTX 3050 Ti：有聲調＋免打聲調聯合 MRT 微調）

本手冊供訓練用筆電（NVIDIA RTX 3050 Ti 4 GB VRAM，`.venv-distill`）直接依序複製貼上執行，目標是產出同時兼顧**一般有聲調**與**免打聲調模式**的最佳 `10.12 MB` int8 `best.zlm`。

---

## 0. 同步最新程式碼

```powershell
git pull origin main
```

確認以下兩份已更新：
- `crates/zhuin-core/examples/mrt_dump.rs`（支援 `--toneless` 與不等長 Levenshtein 風險計算）
- `tools/distill/train_mrt.py`（支援 `--train-toneless` / `--val-toneless` 聯合訓練與 `--max-toned-regress` 防退化防線）

> 請確認筆電上的模型資料夾路徑（以下範例假設為 `build\model-0.15.1`，若你的路徑不同，如 `model`，請自行替換）。

---

## 1. 準備純漢字子句與「有聲調」MRT 候選（若筆電已有可跳過）

若 `data\distill\mrt\train_clauses.txt`、`val_clauses.txt`、`mrt_train.tsv`、`mrt_val.tsv` 已存在，直接跳到 **步驟 2**。

```powershell
# 1-1. 從無洩漏分片抽樣純漢字子句（4–24 字）
.\.venv-distill\Scripts\python.exe tools\distill\export_shards_text.py `
  --shards data\distill\shards\train --out data\distill\mrt\train_clauses.txt --max-clauses 500000
.\.venv-distill\Scripts\python.exe tools\distill\export_shards_text.py `
  --shards data\distill\shards\val --out data\distill\mrt\val_clauses.txt --max-clauses 30000

# 1-2. 挖掘「有聲調」Top-8 硬負樣本
cargo run --release -p zhuin-core --example mrt_dump -- `
  build\model-0.15.1 data\distill\mrt\train_clauses.txt data\distill\mrt\mrt_train.tsv `
  --nbest 8 --max-groups 150000 --easy-keep 0.25

cargo run --release -p zhuin-core --example mrt_dump -- `
  build\model-0.15.1 data\distill\mrt\val_clauses.txt data\distill\mrt\mrt_val.tsv `
  --nbest 8 --max-groups 6000 --easy-keep 0.25
```

---

## 2. 挖掘「免打聲調」Top-8 切分歧義硬負樣本

使用剛升級的 `--toneless` 旗標，針對無聲調黏連切錯邊界的候選（如「是我們／說們」「十萬人／栓人」）挖掘訓練與驗證組：

```powershell
cargo run --release -p zhuin-core --example mrt_dump -- `
  build\model-0.15.1 data\distill\mrt\train_clauses.txt data\distill\mrt\mrt_train_toneless.tsv `
  --toneless --nbest 8 --max-groups 150000 --easy-keep 0.25

cargo run --release -p zhuin-core --example mrt_dump -- `
  build\model-0.15.1 data\distill\mrt\val_clauses.txt data\distill\mrt\mrt_val_toneless.tsv `
  --toneless --nbest 8 --max-groups 6000 --easy-keep 0.25
```

---

## 3. 執行「有聲調＋免打聲調」聯合 MRT 微調

以階段一 `runs\student-base\best.pt`（或階段二 `runs\student-mrt\best.pt`）為起點，透過 `--kl-anchor 0.05` 與 `--max-toned-regress 0.05` 確保有聲調不退化、同時大幅壓低免打聲調的每百字選字次數（尖峰 VRAM < 800 MB，RTX 3050 Ti 約需 20–35 分鐘）：

```powershell
.\.venv-distill\Scripts\python.exe tools\distill\train_mrt.py `
  --vocab data\distill\vocab.tsv `
  --init runs\student-base\best.pt `
  --train data\distill\mrt\mrt_train.tsv `
  --val data\distill\mrt\mrt_val.tsv `
  --train-toneless data\distill\mrt\mrt_train_toneless.tsv `
  --val-toneless data\distill\mrt\mrt_val_toneless.tsv `
  --toneless-weight 0.5 `
  --max-toned-regress 0.05 `
  --kl-anchor 0.05 `
  --ce-weight 0.02 `
  --epochs 3 `
  --out runs\student-mrt-joint
```

訓練過程中每次刷新最佳聯合分數時，會自動匯出 `runs\student-mrt-joint\best.zlm`（10.12 MB int8）。

---

## 4. 獨立 Held-Out 測試集驗收（消融對照數據）

先準備一個暫時評測資料夾放新的 `best.zlm` + `vocab.tsv`：

```powershell
New-Item -ItemType Directory -Force runs\eval-joint | Out-Null
Copy-Item runs\student-mrt-joint\best.zlm runs\eval-joint\rerank.zlm
Copy-Item data\distill\vocab.tsv runs\eval-joint\vocab.tsv
```

### 4-1. 驗收「一般有聲調」準確率（目標：維持或優於 `0.15.1` 的 PTT 2.73 / 八卦 2.98 / Dcard 1.61）
```powershell
foreach ($ds in @("data\forum\ptt.tsv", "data\forum\gossip.tsv", "data\forum\dcard.tsv")) {
  Write-Host "=== Toned: $ds ==="
  cargo run --release -p zhuin-cli -- eval --model build\model-0.15.1 --test $ds --tai --rerank runs\eval-joint
}
```

### 4-2. 驗收「免打聲調無空白符號流」準確率（目標：顯著優於 `0.19.0` 的口語 0.60 / Dcard 3.76 / PTT 5.04）
```powershell
foreach ($ds in @("data\regress\colloquial.tsv", "data\forum\dcard.tsv", "data\forum\ptt.tsv")) {
  Write-Host "=== Toneless-stream: $ds ==="
  cargo run --release -p zhuin-cli -- eval --model build\model-0.15.1 --test $ds --tai --toneless-stream --rerank runs\eval-joint
}
```

### 4-3. 驗收 3 份核心回歸集（目標：維持 100%）
```powershell
foreach ($ds in @("data\regress\colloquial.tsv", "data\regress\own_tone.tsv", "data\regress\net_terms.tsv")) {
  Write-Host "=== Regress: $ds ==="
  cargo run --release -p zhuin-cli -- eval --model build\model-0.15.1 --test $ds --tai --rerank runs\eval-joint
}
```

> 若想微調權重 `w`（預設 `0.55`），可加上 `--rerank-weight 0.50` 或 `0.60` 掃描比較。

---

## 5. 驗收通過後帶回桌機整合

只要把筆電上的 **`runs\student-mrt-joint\best.zlm`**（約 10.12 MB）複製回桌機即可：

1. 覆蓋桌機的 `build\model-0.15.1\rerank\rerank.zlm`
2. 重新打包單一離線 HTML 展示檔（自動內嵌新模型）：
   ```powershell
   python tools\build_offline_demo.py
   ```
3. 把步驟 4 的評測數字記錄進 `docs/BASELINE.md`（競賽簡報消融實驗表直接可用），接著打包新版 MSI 即可。
