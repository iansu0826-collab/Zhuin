# 筆電待辦：訓練資料洩漏掃描（2026-11-29）

> 交給**訓練用筆電**（RTX 3050 Ti、`.venv-distill`、存有 `data/distill/` 與 `runs/`）執行。
> 背景見 [REGRESSION_REPORT.md](REGRESSION_REPORT.md) 的 **P1-1**。可以直接把本文件交給筆電上的 Claude Code 照做。

## 為什麼要做

`tools/distill/prepare_data.py` 的測試集洩漏過濾器原本有兩個漏洞，已在桌機修好（`bd86597` 之前的 `1ad2828`）：

1. 只有在語料切出來的子句和測試句**完全相同**時才攔得到。論壇長句常常沒有標點，測試句嵌在裡面就會漏掉（探測：6,065/6,066 句漏網）。
2. 開 `--keep-tai` 時，語料保留「臺」，排除集合卻是「台」，含臺的測試句全部漏網。

筆電上既有的 `data/distill/shards`（8,000 萬 tokens，`--hf-preset all --max-chars 80000000`）和 MRT 子句，都是用**舊**過濾器產生的。如果裡面有不少測試句，目前的論壇集分數（PTT 2.67 / 八卦 2.94 / Dcard 1.57、免聲調 3.74 / 4.94）可能偏樂觀。這件事只能在筆電做，因為資料只在筆電上。

（Python NumPy 參考推論與 Rust `ZlmScorer` 的分數對齊已在桌機驗證完畢：精確路徑 204 句最大差 1.8e-5 nats，不需要在筆電做。）

---

## 0. 從 GitHub 同步

```powershell
cd <筆電上的 Zhuin 專案資料夾>
git status            # 若有未提交的修改，先 git stash 或 commit，避免衝突
git pull origin main
git log --oneline -3  # 最上面應該包含 bd86597（妮 ㄋㄧ）與 1ad2828（迴歸驗證）
```

確認新工具存在：`tools/distill/scan_leaks.py`、`tools/distill/check_zlm_parity.py`。

```powershell
.\.venv-distill\Scripts\Activate.ps1
cargo build --release
```

## 1. 執行掃描（必做，約數分鐘，唯讀不改資料）

```powershell
cd tools\distill
python scan_leaks.py --vocab ..\..\data\distill\vocab.tsv `
    --shards ..\..\data\distill\shards `
    --text "..\..\data\distill\mrt\*_clauses.txt" `
    --exclude "..\..\data\forum\*.tsv" "..\..\data\regress\*.tsv" `
    --report ..\..\docs\LEAK_SCAN.md
cd ..\..
```

- 若 MRT 子句不在 `data/distill/mrt/`（例如聯合 MRT 用了另一個資料夾，像 `data/distill/mrt-joint*/`），把 `--text` 改成實際路徑，可以給多個 glob。
- 免聲調的 `mrt_*_toneless.tsv` 也是從同一批子句挖出來的，掃子句就夠了。
- 輸出 `docs/LEAK_SCAN.md`：每個資料來源的樣本數、含測試句的筆數與比例、依測試檔的分布、最常出現的測試句和範例。

## 2. 判讀與決定

看 `LEAK_SCAN.md` 中 `shards/train` 與 MRT 子句的結果：

| 情況 | 處置 |
|---|---|
| 「不同的測試句／子句」中，來自 `data/forum/*.tsv` 的**完整測試句**不到 6,000 句的 1%（< 60 句），而且命中多半是通用短語（例如「也不是不行」） | **不必重訓**。把報告提交推送即可（第 4 步）。 |
| 論壇完整測試句命中 ≥ 1%，或 `shards/val` / `val_clauses.txt` 有明顯命中（會污染選模型用的驗證集） | **需要重訓**（第 3 步），並重新取得論壇集基準。 |
| 拿不準 | 先只做第 4 步把報告推上去，回桌機討論後再決定。 |

注意：`data/regress/*.tsv` 有些是 4–6 字的常見口語子句，訓練語料自然會出現，這類命中影響很小。重點看**論壇集長句**。

## 3.（只在需要時）重新產生資料並重訓

> 耗時：資料重建數小時（Hugging Face 串流）＋ 階段一蒸餾（依當初設定）＋ MRT 約 15–25 分鐘。開始前先備份 `runs/student-mrt-joint-v2/` 與 `data/distill/`。

1. 用修好的過濾器重建分片（參數和當初相同）：
   ```powershell
   python tools/distill/prepare_data.py --vocab data/distill/vocab.tsv --out data/distill/shards-v2 --hf-preset all --max-chars 80000000
   ```
   完成後用第 1 步的指令對 `shards-v2` 再掃一次，必須是 0 或接近 0。
2. 階段一蒸餾：照 [tools/distill/README.md](../tools/distill/README.md) 第三節，`--shards` 改成 `data/distill/shards-v2`，輸出到新的 `runs/student-base-v2`。
3. 匯出子句與挖硬負樣本：照 README 第五節 1–2 步，`--shards` 用 `shards-v2`。有聲調與免聲調各跑一次（免聲調加 `--toneless`，輸出 `mrt_train_toneless.tsv` / `mrt_val_toneless.tsv`）。
4. 聯合 MRT（joint-v2 當初的確切指令沒有記錄在 repo，請先查筆電 `runs/student-mrt-joint-v2/` 裡的 log 或 shell 歷史；若找不到，用下列預設值）：
   ```powershell
   python tools/distill/train_mrt.py --vocab data/distill/vocab.tsv --init runs/student-base-v2/best.pt `
       --train data/distill/mrt/mrt_train.tsv --val data/distill/mrt/mrt_val.tsv `
       --train-toneless data/distill/mrt/mrt_train_toneless.tsv --val-toneless data/distill/mrt/mrt_val_toneless.tsv `
       --out runs/student-mrt-joint-v3 --weight 0.55 --kl-anchor 0.05 --ce-weight 0.02 `
       --batch-groups 8 --grad-accum 8 --epochs 3 --lr 1.5e-4 --amp fp16
   ```
5. 端到端驗收（`vocab.tsv` 複製到 `runs/student-mrt-joint-v3/`）：
   ```powershell
   foreach ($t in 'ptt','gossip','dcard') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\forum\$t.tsv" --tai --rerank runs\student-mrt-joint-v3 }
   foreach ($t in 'colloquial','own_tone','net_terms') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\regress\$t.tsv" --tai --rerank runs\student-mrt-joint-v3 }
   foreach ($t in 'dcard','ptt') { .\target\release\zhuin.exe eval --model build\model-0.15.1 --test "data\forum\$t.tsv" --tai --toneless-stream --rerank runs\student-mrt-joint-v3 }
   ```
   新分數就是**無洩漏的新基準**。即使比 0.21 略差也屬正常，代表舊分數有偏樂觀的成分。

## 4. 回傳給桌機

```powershell
git add docs/LEAK_SCAN.md
git commit -m "docs: leak scan of distillation / MRT training data"
git push origin main
```

- 只提交報告。**不要**把 `data/distill/`、`runs/`、`.zlm`、`.pt` 加進 git（`.gitignore` 已排除）。
- 如果重訓了，把 `runs/student-mrt-joint-v3/best.zlm` 和 `vocab.tsv` 用隨身碟或雲端複製到桌機，並把第 3.5 步的分數貼進 `LEAK_SCAN.md` 一起推送。

## 附註

- 論壇集上的 rerank 權重 `w=0.55` 當初是用 `eval_student.py` 在論壇集上掃出來的。這是在測試集上調了一個純量，影響很小；若要嚴格，可以改用 `mrt_val.tsv` 掃權重。
