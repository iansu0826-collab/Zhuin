# 桌機待辦：換上無洩漏的 joint-v3 重排模型（2026-11-29）

> 筆電已完成 [LAPTOP_TASKS.md](LAPTOP_TASKS.md) 的洩漏掃描與重訓。完整數據見 [LEAK_SCAN.md](LEAK_SCAN.md)。可以直接把本文件交給桌機上的 Claude Code 照做。

## 背景（一段話）

舊的訓練資料是用有漏洞的過濾器產生的：6,000 句論壇測試句中有 899 句（15%）出現在第一階段訓練資料，驗證集也有命中，所以 joint-v2 的論壇分數偏樂觀。筆電用修好的過濾器重建資料（0 洩漏），重跑「第一階段蒸餾 → 挖硬負樣本 → 聯合 MRT」，得到 **joint-v3**。也在無洩漏驗證集上重掃 rerank 權重，確認 **w = 0.55** 仍是最佳值。

## 新基準（每百字選字次數，越低越好；`--tai`，w = 0.55）

| 測試集 | joint-v2（舊，有洩漏） | **joint-v3（新，無洩漏）** |
|---|---:|---:|
| PTT | 2.67 | **2.73** |
| 八卦 | 2.94 | **3.00** |
| Dcard | 1.57 | **1.64** |
| colloquial | 0.60 | **0.60** |
| own_tone | 0.00 | **0.85**（一句：「你說得很清楚」→「你說的很清楚」） |
| net_terms | 0.00 | **0.00** |
| Dcard 免聲調 | 3.74 | **3.82** |
| PTT 免聲調 | 4.94 | **4.95** |

論壇分數略差 0.01–0.08 **不是退步**，而是拿掉「背到測試句」的成分後的真實水準。之後所有比較都以 joint-v3 這一欄為準。

---

## 0. 從 GitHub 同步

```powershell
cd <桌機上的 Zhuin 專案資料夾>
git status            # 有未提交的修改先 commit 或 stash
git pull origin main
git log --oneline -3  # 應包含 df0feb7（確認 w=0.55）與 83f560c（重訓結果）
```

## 1. 從筆電拿到的檔案

用隨身碟或雲端，從筆電複製：

| 筆電路徑 | 用途 | 必要 |
|---|---|---|
| `runs\student-mrt-joint-v3\best.zlm`（10,122,048 bytes） | 新的 ZLM1 int8 重排模型 | **必要** |
| `runs\student-mrt-joint-v3\best.pt`（約 40 MB） | MRT PyTorch 權重，之後要在桌機繼續微調才需要 | 選用 |
| `runs\student-base-v2\best.pt`（約 120 MB） | 無洩漏的第一階段模型，之後重跑 MRT 才需要 | 選用 |

`vocab.tsv` **不用帶**，和桌機現有的 `build\model-0.15.1\rerank\vocab.tsv` 完全相同（SHA-256 開頭 `8f047232c951fb57`）。

先確認檔案完整（應印出 `00F619D246B38C2F`）：

```powershell
(Get-FileHash <放 best.zlm 的位置>\best.zlm).Hash.Substring(0,16)
```

## 2. 換上新模型

```powershell
Copy-Item build\model-0.15.1\rerank\rerank.zlm build\model-0.15.1\rerank\rerank-joint-v2.zlm   # 備份舊的
Copy-Item <放 best.zlm 的位置>\best.zlm build\model-0.15.1\rerank\rerank.zlm -Force
(Get-FileHash build\model-0.15.1\rerank\rerank.zlm).Hash.Substring(0,16)   # 00F619D246B38C2F
```

`rerank-joint-v2.zlm` 只是本機備份，不要加進 git，也不要打包進安裝檔。

## 3. 端到端驗收（應重現上表 joint-v3 欄）

```powershell
cargo build --release
foreach ($t in 'ptt','gossip','dcard') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\forum\$t.tsv" --tai --rerank build\model-0.15.1\rerank }
foreach ($t in 'colloquial','own_tone','net_terms') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\regress\$t.tsv" --tai --rerank build\model-0.15.1\rerank }
foreach ($t in 'dcard','ptt') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\forum\$t.tsv" --tai --toneless-stream --rerank build\model-0.15.1\rerank }
```

筆電用安裝版 `C:\Program Files\Zhuin\0.21.1\model\model.bin`（398 MB，和 `build\model-0.15.1` 是同一個 n-gram：用它跑舊 joint-v2 完全重現 2.67 / 2.94 / 1.57 / 3.74 / 4.94）。桌機分數應與上表一致；若差超過 0.01，先比對 `model.bin` 的雜湊。

ZLM1 對齊檢查筆電已跑過（`mrt-v2/val_clauses.txt` 前 204 句，`ZHUIN_ZLM_FAST_INT8=0`）：NumPy 與 Rust `ZlmScorer` 平均差 4.0e-6、最大差 1.85e-5 nats，超過 1e-3 的 0 句，桌機不必重做。

## 4. 更新文件與發版

1. 把第 3 步的分數記進 `docs/BASELINE.md`，標明「joint-v3，無洩漏訓練資料，w=0.55 在 mrt_val 上確認」。
2. 搜尋仍引用舊分數的地方，改成新基準，或註明那是 joint-v2 的分數：
   ```powershell
   git grep -n -e "2\.67" -e "2\.94" -e "1\.57" -e "3\.74" -e "4\.94" -- docs README.md tools
   ```
   重點：`README.md`、`docs/REGRESSION_REPORT.md`、`tools/distill/README.md`、release notes。
3. 重新打包離線展示檔（會內嵌新模型）：
   ```powershell
   python tools\build_offline_demo.py
   ```
4. 版本號與 release notes 寫明：「重排模型改為無洩漏重訓的 joint-v3，論壇分數略降屬預期（舊分數偏樂觀）」，然後照平常流程打包 MSI。
5. 提交並推送（**不要**把 `.zlm`、`.pt`、`build/` 加進 git）。

## 5.（選用）後續可做

- `own_tone` 的「說得／說的」退步：可以加進回歸集觀察，或在 MRT 資料裡加權「的／得／地」的難例。
- 提升模型品質的方向（依投入少、收益大排序）：處理正確答案不在 n-gram 前 8 名的情況（免聲調訓練子句有 93,101 句因此被跳過）、第一階段多訓練幾步（15,000 步時驗證損失仍在下降）、擴充論壇口語語料。
- 筆電上的產物都保留著：`data/distill/shards-v2`、`data/distill/mrt-v2`、`runs/student-base-v2`、`runs/student-mrt-joint-v3`；重訓前的備份在筆電 `D:\Zhuin-backup-2026-11-29`。
