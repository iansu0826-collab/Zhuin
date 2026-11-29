# Zhuin `v0.21.1` 迴歸驗證報告（Regression Verification Report）

> 依 [REGRESSION_VERIFICATION_PLAN.md](REGRESSION_VERIFICATION_PLAN.md) 執行，2026-11-28，本機桌機（16 執行緒、32 GB RAM、Windows 11、Rust 1.100.0、Python 3.14.3、Node 26）。
> 模型：`build/model-0.15.1/model.bin`（398 MB）＋ `rerank/rerank.zlm`（與 `runs/student-mrt-joint-v2/best.zlm` SHA-256 相同：`958d5d23…b858`）。
> **結果：本報告的修正已隨 `0.21.2` 發佈**（見 [RELEASE_NOTES.md](RELEASE_NOTES.md)）。本報告的論壇分數都是以 `joint-v2` 量測；P1-1 導致重訓後，0.21.2 改用無洩漏的 `joint-v3`，新基準見 [BASELINE.md](BASELINE.md) 0.21.2 節。
> 範圍：工作區**未提交**之變更（前次對話已補的測試／腳本，加上本次的修正，見〈本次修改的檔案〉）。

## 總結

| 項目 | 結果 |
|---|---|
| P0（致命阻斷） | **0** |
| P1（嚴重退化） | **1**：蒸餾資料洩漏過濾器有漏洞（已修正，但無法回溯檢查既有訓練資料） |
| P2（功能異常） | **3**：免聲調長組字區逐鍵延遲超過 50 ms 門檻（已修正，見 P2-1）；X-Ray 重算時組字區累加（已修正）；純中文誤判英文 2 句（`su` ＋空白，已修正，見 P2-3） |
| P3（體驗與維護） | **4**：`engine-check.ps1` rerank 關閉檢查過弱（已修正）；`resource-check.ps1` 預設鍵序含無效音節（已修正）；免聲調下 `typo` 開關無作用（已修正）；舊版本資料夾 `0.21.0` 留在 Program Files（非問題，等重新開機） |
| 準確率基準 | **全部與 0.21 聯合 MRT 基準相同，零退化** |
| 測試 | `cargo test --workspace --release` **172 passed, 0 failed**；真實模型 Fuzz **120 萬步 0 Panic** |

**未能在本機自動化執行的項目**（需要手動在桌面上操作或會更動系統，見文末）：MSI 安裝／熱升級／解除安裝冒煙測試、TSF 實機打字（密碼／URL／私密欄位、WPF/瀏覽器）、多螢幕 DPI、觸控鍵盤互動、導覽 `IS_PRIVATE` 實測。（Python NumPy 參考推論與 Rust 對齊原列於此，後來已在桌機完成，見階段六。）

---

## 階段一：靜態編譯、依賴與腳本語法

| 檢查 | 結果 |
|---|---|
| `cargo build --release --workspace`（x64） | ✅ 通過 |
| `cargo build --release --target i686-pc-windows-msvc -p zhuin-ffi` | ✅ 通過 |
| `cargo build --release --target wasm32-unknown-unknown -p zhuin-wasm` | ✅ 通過（1,605,154 bytes） |
| `cargo check/build --manifest-path tools/newword/Cargo.toml --release` | ✅ 通過；缺參數、檔案不存在、數字格式錯誤 → 退出碼 2 並印出用法（不 Panic）；小型語料實跑正常 |
| CMake x64 / x86 Release（`zhuin_tip`、`zhuin_settings`、`zhuin_keyboard`、`zhuin_candidate_preview`） | ✅ 零警告 |
| `dumpbin /dependents`：x64/x86 `zhuin_ffi.dll` | ✅ 只有 `bcryptprimitives`、`KERNEL32`、`ntdll`、`api-ms-win-core-synch` |
| `dumpbin /dependents`：x64/x86 `zhuin_tip.dll`、`zhuin_settings.exe`、`zhuin_keyboard.exe` | ✅ 無 `vcruntime*` / `msvcp*` / `ucrtbase` / `api-ms-win-crt-*` |
| `python -W error -m py_compile tools/*.py tools/distill/*.py`（33 檔） | ✅ 零警告；所有文字模式 `open()` 都有指定 `encoding` |
| `cargo clippy` | ⚠️ 本機沒有安裝 clippy，未執行 |

## 階段二：核心單元測試與擴充 Fuzz

- `cargo test --workspace --release`：**172 passed, 0 failed**（core 16 + audit_regressions 18 + fuzz 1 + light_tone 6 + sample_model 5 + session 106 + toneless 12 + ffi 8）。
  - 新增的回歸測試都通過：`ZLM1` 增量 KV cache 與冷計算一致（含 64 字前文超過視窗、退格、中段修改）、X-Ray 跟著 `use_rerank` 開關、擴充 B 區字元的 UTF-16 游標／選取／游標詞不切半 surrogate、免聲調＋四組模糊音＋容錯 40 鍵最壞情況、FFI 全部選項名稱往返、`reconvert` + Esc 還原、4 執行緒同時寫 `user.tsv` 不損毀 TSV 行。
- **真實模型 Fuzz**（`ZHUIN_MODEL=build/model-0.15.1`，含 `ZLM1`）：12 seeds × 100,000 步 = **120 萬步，0 Panic**，游標／選取／游標詞 UTF-16 邊界、候選頁不越界、X-Ray JSON 格式等不變量全部成立。Fuzz 會隨機切換 `toneless`、`numbers_first`、`select_to_word`、`emoji_unnumbered`、`tai`、`typo`、模糊音、`rerank`，並注入 `reconvert`、`set_context`（含 64 字）、`clear_history`、`inspect_xray_json`。
  - 單步最慢 368–1,630 ms，幾乎都在 `toneless=true` ＋ `typo` ＋ 模糊音 ＋ `rerank` 且組字 15–28 字時（6 個程序並行，有 CPU 競爭，數字偏高），見 **P2-1**。
- 為了能把 120 萬步拆成多個程序並行，`fuzz.rs` 新增 `ZHUIN_FUZZ_SEED_FIRST`，並在最慢步驟印出組字內容與當時的選項。

## 階段三：真實模型準確率與效能基準

全部使用 `--tai --rerank build/model-0.15.1/rerank`（`w=0.55`）。

| 測試集 | 模式 | 門檻 | 實測 | 判定 |
|---|---|---|---|---|
| `regress/colloquial.tsv` | 一般大千 | 0 退化 | 句 100%、0.60 次/百字（已知「好啊／好阿」異體） | ✅ |
| `regress/own_tone.tsv`（含 `--strict-light`） | 一般大千 | 0 退化 | 100%、0.00 | ✅ |
| `regress/net_terms.tsv` | 一般大千 | 0 退化 | 100%、0.00 | ✅ |
| `forum/ptt.tsv` | 一般大千＋`ZLM1` | ≤ 2.73 | **2.67**（句 top5 90.50%、字 96.86%） | ✅ 與基準相同 |
| `forum/gossip.tsv` | 一般大千＋`ZLM1` | ≤ 2.98 | **2.94** | ✅ 與基準相同 |
| `forum/dcard.tsv` | 一般大千＋`ZLM1` | ≤ 1.61 | **1.57** | ✅ 與基準相同 |
| `forum/dcard.tsv` | `--toneless-stream` | 字 ≥ 93.9%、≤ 3.76 | 字 **94.00%**、**3.74** | ✅ |
| `forum/ptt.tsv` | `--toneless-stream` | 字 ≥ 92.1%、≤ 5.04 | 字 **92.31%**、**4.94** | ✅ |
| `regress/colloquial.tsv` | `--toneless-stream` | — | 句 100%、字 98.21%、1.19 | ✅ |
| `regress/mixed_english.tsv` | `eval-mixed` | ≥ 99.69% | **325/326（99.69%）**（唯一失敗 `ru020 ` → 簡單，已知） | ✅ |
| 純中文誤判為英文 | `eval-mixed --zh-test` | **0** | 修正前 PTT 0、Dcard **1**、八卦 **1**（/2000）；修正後 **0 / 0 / 0** | ✅ 見 **P2-3** |
| SIMD 精確路徑 `ZHUIN_ZLM_FAST_INT8=0` | PTT / Dcard | 不翻轉排名 | 2.66 / 1.57（快速 `i8×i8` 為 2.67 / 1.57） | ✅ 差距 ≤ 0.01 |

**免聲調逐鍵延遲**（新增 `examples/toneless_latency.rs`，Dcard 前 300 句轉成無聲調無空白鍵序，共 6,129 鍵，單執行緒、機器空閒）：

| 設定 | p50 | p95 | p99 | max | > 50 ms |
|---|---:|---:|---:|---:|---:|
| toneless | 5.09 | 18.97 | 33.70 | 73.17 | 11 鍵（0.18%） |
| ＋rerank | 11.54 | 32.14 | 46.72 | 88.38 | 44 鍵 |
| ＋typo | 5.05 | 18.96 | 33.95 | 73.19 | 11 鍵 |
| ＋fuzzy（4 組） | 6.71 | 25.12 | 45.85 | 98.27 | 45 鍵 |
| ＋typo＋fuzzy＋rerank | 13.49 | 38.78 | 58.02 | **117.05** | **119 鍵（1.9%）** |

## 階段四：C ABI、32 位元碎片化與 WASM 離線沙盒

- **FFI 選用符號相容性（盲點 4）**：`engine_host.cpp` 把 `zhuin_session_cursor_word`、`zhuin_session_clear_history` 當成選用符號載入，呼叫處都有先檢查 NULL；`xray_window.cpp` 少了 `zhuin_session_xray_json` 時會顯示「版本過舊」而不會崩潰；舊版 DLL 不認得的 `set_option` 名稱會回傳 0，被安全忽略。✅
- **FFI 空指標、壞位元組與超大索引**：新增的測試涵蓋 `reconvert`、`set_context`、`clear_history`、`xray_json`、`selection`、`cursor_word` 傳入 NULL session、NULL 字串和非 UTF-8 的情況。✅
- **並行寫學習檔**：4 執行緒 × 30 句 ＋ `reload_learning`，`user.tsv` 每行格式都完整。✅（計畫要求的 8 個**行程**、持續 10 秒壓力測試沒有做，只做了執行緒版本）
- **`resource-check.ps1`（盲點 3）**：

| 程序 | 選項 | 可用最大區塊 | 開啟 | 私有記憶體 | 逐鍵 p50 / p95 / max (ms) |
|---|---|---:|---|---:|---|
| x86 | 預設 | 1,332 MB | 296 ms ✅ | 24.6 MB | 0.02 / 4.93 / 9.75 |
| x86 | rerank | 1,337 MB | 300 ms ✅ | 26.4 MB | 0.02 / 13.44 / 19.98 |
| x86 | rerank＋toneless | 1,333 MB | 283 ms ✅ | 25.9 MB | 48.53 / 245.85 / 270.26 |
| x86 | toneless | 1,344 MB | 287 ms ✅ | 24.6 MB | 33.65 / 236.56 / 267.40 |
| x86 | **碎片化 400 MB**＋rerank＋toneless | 400 MB | 274 ms ✅ | 25.6 MB | 48.00 / 244.44 / 268.85 |
| x86 | **碎片化 288 MB**＋rerank＋toneless | 288 MB | `zhuin_open` 回傳 NULL（優雅失敗，不崩潰）✅ | — | — |
| x64 | rerank | — | 206 ms ✅ | 32.1 MB | 0.02 / 9.45 / 14.34 |
| x64 | toneless | — | 205 ms ✅ | 29.6 MB | 21.18 / 166.60 / 187.69 |
| x64 | rerank＋toneless | — | 205 ms ✅ | 31.1 MB | 34.75 / 173.16 / 188.64 |

  > 這裡的免聲調鍵序是**一次打完不送出的 48 鍵（約 24 音節）**，屬於壓力情境；延遲隨組字長度上升，見 **P2-1**。
- **WASM**（盲點 5，及 3.2）：
  - `tools/build_offline_demo.py` 寫死 `build/model-0.15.1/rerank/`，但這個 `rerank.zlm` **就是** joint-v2 `best.zlm`（SHA-256 相同），路徑沒有指錯。✅
  - `web/zhuin-demo-offline.html` 內嵌的 wasm、`web-model.bin`、`rerank.zlm`、`vocab.tsv` 解壓後與目前建置產物**逐位元組相同**，外殼 HTML 與目前的 `web/index.html` 相同；頁面只有兩個 GitHub 外部**超連結**，沒有外部資源載入。✅
  - Node 無頭壓力測試（直接載入 wasm、模型、ZLM）：5,000 次隨機操作（按鍵、特殊鍵、切換選項、64 字前文、`reconvert`、選字），**0 個無效 JSON**；`memory.buffer` 從頭到尾維持 **85.9 MB**；另外跑 20,000 次 `alloc`/`set_context`/`dealloc` 往返，**記憶體零增長**。✅ 最慢單次 552 ms（同 P2-1，免聲調長組字）。
  - 瀏覽器 `file://` 實機開啟與 Console 檢查**沒有做**（本次用 Node 驗證同一份 wasm）。

## 階段五：Windows 外殼與 MSI

- `zhuin_candidate_preview.exe` x64 / x86：各輸出 **65 張 PNG**（淺色／深色、150%、橫式、格狀、選單、9 個設定分頁、導覽 7 步、色票），退出碼 0，沒有空檔。✅
- **MSI 內容（盲點 2）**：唯讀查詢 `build/Zhuin-0.21.1.msi` 的 File 表，`x64\zhuin_keyboard.exe`、`model\rerank\rerank.zlm`、`vocab.tsv`、`licenses\` 下 5 份授權檔都有打包，與更新後的 `smoke-test.ps1` 檢查清單一致。✅
- **安裝目錄 ACL**（已安裝的 `C:\Program Files\Zhuin\0.21.1`）：`Users` 和 `ALL APPLICATION PACKAGES` 只有 `RX`，沒有寫入權限；`rerank.zlm` 也一樣。✅
- **`engine-check.ps1`（更新版）對已安裝的 0.21.1 DLL**：13/13 PASS（ABI 14、`su3cl3`→你好、`reconvert`、X-Ray JSON、免聲調、ZLM1 背景載入、關閉 rerank）。✅（但最後一項過弱，見 **P3-1**）
- **沒有執行**：`smoke-test.ps1` 會安裝並**解除安裝** MSI，會把目前正在用的輸入法移除；熱升級（FilesInUse）也需要在桌面上實際操作。請在 VM 或可以重新安裝的環境手動執行（指令見文末）。

## 階段六：訓練與資料工具鏈

- 用 [prepare_data.py](../tools/distill/prepare_data.py) 的 `extract_samples` 對 6,066 句測試集金句做洩漏探測：

| 輸入 | 修正前漏網 | 修正後漏網 |
|---|---:|---:|
| 原句（子句模式 / 多子句模式） | 0 / 0 | 0 / 0 |
| 前後加標點 | 0 | 0 |
| **嵌在較長、無標點的子句中**（如「我覺得＋金句＋真的很好」） | **6,065 / 6,066** | **0** |
| **台→臺 變體 ＋ `--keep-tai`** | **276 / 276** | **0** |
| 台→臺 變體（預設） | 0 | 0 |
| 正常非測試句（防誤殺） | 3/3 保留 | 3/3 保留 |

  → **P1-1**。

---

## 問題清單

### P1-1　蒸餾訓練資料洩漏過濾器有兩個漏洞（已修正，已重訓）
- **現象**：①只有在語料切出來的子句和測試句**完全相同**時才會攔下；論壇常見的長句沒有標點，測試句嵌在裡面就會漏掉（探測結果：6,065/6,066 句漏網）。②開啟 `--keep-tai` 時，語料保留「臺」，但排除集合已經正規化成「台」，所以含臺的測試句全部漏網。
- **影響（2026-11-29 筆電掃描，[LEAK_SCAN.md](LEAK_SCAN.md)）**：既有 `shards/train` 含 **899 句（15%）完整論壇測試句**，其中 ≥7 字 191 句，不少是同一篇貼文（「水桶一個月處分」×29、「朱學恒強吻鍾沛君」×2）；選模型用的 `shards/val` 110 句、MRT `val_clauses.txt` 62 句也有命中。`joint-v2` 的論壇集分數偏樂觀。
- **處置（已完成）**：筆電用修正後的過濾器重建資料（0 洩漏）並重訓出 `joint-v3`，w = 0.55 在無洩漏驗證集上確認仍為最佳；無洩漏基準 PTT 2.73 / 八卦 3.00 / Dcard 1.64、免聲調 3.82 / 4.95，桌機重現一致，0.21.2 改用 `joint-v3`（見 [LEAK_SCAN.md](LEAK_SCAN.md)、[BASELINE.md](BASELINE.md)）。
- **修正**：新增 `leak_key()`（NFKC 全形轉半形、臺→台，只用在比對），以及 `ExcludedSet.contains_leak()`：先依 4 字前綴建索引，再檢查語料片段中**任何位置**是否含有 ≥ 4 字的測試句或子句。成本約為每個字元一次 dict 查詢。
- **建議**：在筆電上用修正後的過濾器掃描既有的 `data/distill/shards` 與 `mrt_dump` 產生的 MRT 資料，統計受影響的筆數。如果比例不可忽略，就重新產生資料並重訓，再重新取得論壇集基準。

### P2-1　免聲調模式逐鍵延遲隨組字長度上升，超過 50 ms 互動門檻（已修正）
- **證據（修正前）**：一般 Dcard 句子在全開（typo＋fuzzy＋rerank）時 p99 58 ms、max 117 ms，1.9% 的按鍵超過 50 ms。連打 24 音節不送出時，x64 p95 167 ms、x86 p95 237–246 ms。Fuzz 在並行 CPU 競爭下最慢 1.6 s。有聲調模式在同樣條件下 p95 ≤ 13 ms。
- **根因**：每按一鍵，`decode_stream` 都從位置 0 重做整條 beam search（57 個 token 約 25 ms，約 19 萬次三連模型查詢），而多打鍵偵測（`convert_stream_in_context`）每一鍵還會再跑 5–39 次「拿掉一鍵」的試算解碼，每次也都從頭開始。
- **修正**（[engine.rs](../crates/zhuin-core/src/engine.rs)，`StreamBeamCache`）：保留最近 64 次免聲調解碼各位置剪枝後的 beam。新的解碼如果和某次快取的開頭相同，就從第一個不同的位置接續搜尋，不再從頭開始。位置 `p` 的 beam 只取決於結束點 ≤ `p` 的格點、前文、選項和學習狀態（`mutation_gen`）；這些在重用前都會逐一比對（格點簽章含 emit、文字、音節），任何不同就整條重算，所以**結果與不用快取完全相同**。總容量上限 16 萬個元素（數 MB，32 位元也適用）。新增 `Engine::stream_beam_cache` 開關，只供量測和測試用。
- **驗證**：
  - 新增 `toneless_beam_cache_gives_identical_results` 測試：40 回合隨機編輯（打字、聲調、空白、退格、游標移動、模糊音、容錯、送出），快取開／關的組字與游標每一鍵都相同。
  - 真實模型 `toneless_latency CHECK=1` 共 58,000+ 鍵（Dcard 句、三句連打、隨機鍵），快取開／關 **0 筆不一致**。
  - `--toneless-stream` Dcard 3.74 / PTT 4.94 / 口語 1.19 不變；`cargo test` 173 passed；x86 與 wasm 可編譯。

  | 情境（逐鍵，ms） | 修正前 p95 / p99 / max | 修正後 p95 / p99 / max | > 50 ms 的鍵 |
  |---|---|---|---|
  | Dcard 句，toneless | 18.97 / 33.70 / 73.17 | 4.08 / 6.25 / 10.79 | 11 → **0** |
  | Dcard 句，全開 | 38.78 / 58.02 / 117.05 | 22.06 / 28.84 / 42.79 | 119 → **0** |
  | 三句連打（約 64 鍵），toneless | 76.67 / 143.06 / 311.68 | 8.93 / 14.97 / 42.54 | 390 → **0** |
  | 三句連打，全開 | 111.34 / 199.97 / 430.26 | 33.68 / 47.82 / 76.01 | 1,093 → 27 |
  | 隨機亂鍵 30 鍵，toneless | 77.24 / 118.35 / 168.26 | 27.71 / 42.98 / 71.69 | 337 → 16 |
  | 隨機亂鍵 30 鍵，全開 | 132.11 / 202.46 / 270.35 | 57.38 / 84.73 / 176.05 | 774 → 240 |

- **剩下的部分**：①長組字開 rerank 時仍有約 0.8% 的鍵超過 50 ms，剩下的主要是 `ZLM1` 對 8 個整句候選的重排；可以只對變動的尾段重新評分，或在組字很長時降低 rerank 的候選數。②隨機亂鍵（大量無效單音符號）時，多打鍵偵測每鍵仍跑數十次試算解碼，每次重建格點約 0.4 ms；可以進一步快取每個起點的格點，或限制每鍵的試算次數。③建議在 CI 加入 `toneless_latency` 守門（例如 Dcard 句 p99 < 50 ms）。

### P2-2　X-Ray 透視室每次重算都會累加組字區（已修正）
- **現象**：`XRayWndState::RunEvaluation` 在 DLL 有 `zhuin_session_clear_history` 時只呼叫它（只清前文），沒有呼叫 `reset`，所以每次重算（例如換範例、勾選選項）都會把按鍵接在上一次的組字後面。用 ctypes 對 x64 DLL 重現：第二次得到「你好你好」。
- **修正**：[xray_window.cpp](../shell/src/xray_window.cpp) 改成先 `reset` 再 `clear_history`。x64/x86 都已重新編譯，**但沒有開視窗實際操作驗證**。

### P2-3　純中文被誤判成英文：「ㄋㄧ」一聲（`su` ＋空白）（已修正）
- **證據（修正前）**：八卦「溫妮變阿姨了」→「溫su 卞阿姨了」；Dcard「吳銓妮律師」→「無權su 律師」。
- **根因**：不是英文判斷邏輯的問題，而是詞典缺讀音。訓練詞典裡的「妮」只有 ㄋㄧˊ，ㄋㄧ 一聲**沒有任何字**，所以 `real_syllable("su ")` 不成立，再加上 `su` 是常見英文短詞，空白後就留成英文。測試集與專案自己的 `net_words.tsv`（妮姬 ㄋㄧ ㄐㄧ）都把「妮」讀成 ㄋㄧ，這也是臺灣常用的讀法。
- **修正**：
  - 新增 `crates/zhuin-core/data/extra_readings.tsv`（目前只有 `妮	ㄋㄧ`）和 `Engine::add_extra_readings()`，`load_model` / `load_model_bytes`（含 WASM）載入時把它加成**既有詞的另一個讀音**，權重等於該詞原有讀音的總和。它不像內建詞（`add_builtin_words`）那樣加詞彙加分或 rerank 保護，詞典裡沒有的詞會略過。
  - `su` ＋空白於是和 `no`、`up`、`ai` 等「與真實一聲中文相撞的英文短詞」相同：組字顯示中文（妮），按 ↓ 可選英文「su」。所以把 `mixed_english.tsv` 中的 `su` 從 `en_short_auto` 移到 `en_cand`（該區的標題就是「Short English words colliding with real 1st-tone Chinese」）。
  - 新增測試 `extra_reading_makes_short_keys_chinese`。
- **驗證**：純中文誤判英文 PTT / Dcard / 八卦 **0 / 0 / 0**（原為 0 / 1 / 1）；混打 325/326 不變；英文前 5,000 詞自動保留 99.92%、含候選 100% 不變；論壇集 2.67 / 2.94 / 1.57 不變（八卦句 top1 80.05% → 80.10%）；免聲調 3.74 / 4.94 不變；回歸集不變；`cargo test` 174 passed。
- **副作用**：打 ㄋㄧˊ 時「妮」在候選清單從第 3 名降到第 4 名（讀音機率被兩個讀音平分）。

### P3-1　`engine-check.ps1` 的「關閉 rerank」檢查過弱（已修正）
- 原本在空的組字狀態下讀 X-Ray，`neural_top` 本來就是空的，所以舊版 0.21.1 DLL 也會 PASS。
- 修正：先打 `w96j0 `（台灣）產生多個候選，檢查 rerank 開啟時 X-Ray 列出神經候選，再關掉 rerank 檢查同一個組字的 `neural_top` 變空。
- 驗證：對已安裝的 0.21.1 DLL 這項檢查 **FAIL**（正確抓到 P2-2 前的 X-Ray 問題）；對新編譯的 DLL 15/15 PASS。

### P3-2　`resource-check.ps1` 預設鍵序含無效音節（已修正）
- 原本的手寫鍵序輸出含「g甕…ejm ruls ej/」，無法用來確認轉換結果。
- 修正：改用從正確讀音產生的 23 音節鍵序（「我媽媽今天下午要去台北車站買兩張到高雄的火車票」，有聲調與免聲調各一組，已用 CLI 確認兩組都轉成這句），並在輸出加上 `INFO/WARN preedit matches the expected sentence`。期望字串用 `\u` 跳脫（Windows PowerShell 5.1 以 ANSI 讀檔）。
- 驗證：x64 / x86 × 預設 / `-Rerank -Toneless` 四種都完全符合。免聲調＋ZLM1 一次打完 23 音節：x64 p95 23 ms、x86 p95 32 ms（舊鍵序因為有無效音節，數字不能直接比）。

### P3-3　免聲調模式下 `typo`（相鄰鍵容錯）完全沒有作用（已修正）
- **根因**：設定頁說明「注音按到旁邊同一類的鍵也找得到，例如 ㄎㄧˇ ㄏㄠˇ 也能打出你好」，也沒有排除免聲調；但免聲調解碼器（`build_syllable_dag` / `matches_at_stream`）只試模糊音，從未呼叫 `typo_alts`，是功能缺口，不是刻意設計。
- **修正**（[engine.rs](../crates/zhuin-core/src/engine.rs)）：免聲調格圖也收錄「本身不存在、但換一個相鄰鍵就成立」的音節，詞庫比對時對這種音節嘗試相鄰鍵拼法，每個詞最多一個，成本 `TONELESS_TYPO_PENALTY = -9.0`。
- **為什麼只修「不存在的音節」、成本為什麼是 -9**：實測三種做法（Dcard 免聲調串流，每百字選字次數；乾淨輸入／注入 5% 相鄰鍵錯字）：

  | 做法 | 乾淨 | 5% 錯字 | 速度 |
  |---|---:|---:|---|
  | 不修（原本） | 3.74 | 7.89 | 28 ms/句 |
  | 合法音節也換鍵（照搬有聲調模式） | 3.87 ✗ | 4.99 | 75 ms/句 ✗ |
  | 只修不存在的音節，成本 -2（有聲調模式的值） | 3.79 ✗ | 6.55 | 32 ms/句 |
  | **只修不存在的音節，成本 -9** | **3.74** | **6.52** | 30 ms/句 |

- **驗證**：乾淨輸入 Dcard 3.74 / PTT 4.95（原 4.94）/ 口語 1.19 不變；注入 5% 錯字 Dcard 7.89 → **6.52**、PTT 8.92 → **7.59**、口語 6.55 → **3.57**；有聲調模式完全不受影響；逐鍵延遲（Dcard 句）開 typo 後 p99 8.9 ms、全開 max 47 ms，仍然沒有任何一鍵超過 50 ms。新增測試 `toneless_adjacent_key_typo_is_corrected`（`ducl` = ㄎㄧㄏㄠ → 你好）。

### P3-4　舊版本資料夾留在 Program Files（非問題）
- `/retire` 有正確執行：`0.21.0` 裡只剩三個當時仍被載入的 DLL，已改名成 `*.old…`，連同資料夾共 6 個路徑都已排入 `PendingFileRenameOperations`，**下次重新開機就會刪除**。這台機器安裝 0.21.1 後還沒重開機而已，不需要修改。

---

## P2-1 殘留（不修改，記錄）
- 免聲調很長的組字（約 64 鍵不送出）又開 rerank 時，仍有約 0.6–0.8% 的鍵超過 50 ms（最大 76 ms）；一般句子已全部低於 50 ms。剩下的時間花在 `ZLM1` 重排 8 個整句候選。要再降只能減少 rerank 候選數或長組字時略過 rerank，兩者都會改變準確率，所以不動。
- 隨機亂鍵（大量無效單音符號）時，多打鍵偵測每鍵仍跑數十次試算解碼，這不是正常打字的情境。

## 本次修改的檔案

| 檔案 | 修改 |
|---|---|
| `tools/distill/prepare_data.py` | P1-1 修正：`leak_key` 正規化 ＋ `ExcludedSet.contains_leak` 子字串比對 |
| `shell/src/xray_window.cpp` | P2-2 修正：重算前先 `reset` |
| `crates/zhuin-core/tests/fuzz.rs` | 新增 `ZHUIN_FUZZ_SEED_FIRST`（拆成多程序並行）、最慢步驟印出組字與選項 |
| `crates/zhuin-core/examples/toneless_latency.rs` | 新增：免聲調逐鍵延遲基準（每次多開一項功能；`JOIN`、`RANDOM`、`CACHE=0`、`CHECK=1` 快取開關對照） |
| `crates/zhuin-core/src/engine.rs` | P2-1 修正：`StreamBeamCache` 免聲調 beam 前綴重用（結果不變） |
| `crates/zhuin-core/tests/toneless.rs` | 新增 `toneless_beam_cache_gives_identical_results` |
| `crates/zhuin-core/data/extra_readings.tsv`、`src/engine.rs`、`src/lib.rs` | P2-3 修正：`add_extra_readings`（妮 ㄋㄧ） |
| `data/regress/mixed_english.tsv` | `su` 由 `en_short_auto` 移至 `en_cand` |
| `crates/zhuin-core/tests/audit_regressions.rs` | 新增 `extra_reading_makes_short_keys_chinese` |
| `crates/zhuin-core/src/engine.rs`、`tests/toneless.rs` | P3-3 修正：免聲調相鄰鍵容錯（`TONELESS_TYPO_PENALTY`）＋測試 `toneless_adjacent_key_typo_is_corrected` |
| `shell/installer/engine-check.ps1` | P3-1 修正：先組字再檢查 rerank 開／關 |
| `shell/installer/resource-check.ps1` | P3-2 修正：由正確讀音產生的鍵序＋結果比對 |
| `tools/distill/scan_leaks.py`、`docs/LAPTOP_TASKS.md` | P1-1 後續：筆電用的洩漏掃描工具與交接文件 |
| `crates/zhuin-core/examples/zlm_score.rs`、`tools/distill/check_zlm_parity.py` | Python NumPy 與 Rust `ZLM1` 分數對齊檢查 |
| `docs/REGRESSION_REPORT.md` | 本報告 |

（工作區其他未提交的變更是前一次對話補的測試與腳本，已在本次驗證中全部執行並通過。）

## 重現指令

```powershell
cargo test --release --workspace
$env:ZHUIN_MODEL="$PWD\build\model-0.15.1"; $env:ZHUIN_FUZZ_SEED_FIRST=1; $env:ZHUIN_FUZZ_SEEDS=2; $env:ZHUIN_FUZZ_STEPS=100000; cargo test --release -p zhuin-core --test fuzz -- --nocapture
cargo run --release -p zhuin-core --example toneless_latency -- build/model-0.15.1 data/forum/dcard.tsv 300
target\release\zhuin.exe eval --model build/model-0.15.1 --test data/forum/ptt.tsv --tai --rerank build/model-0.15.1/rerank
target\release\zhuin.exe eval-mixed --model build/model-0.15.1 --test data/regress/mixed_english.tsv --zh-test data/forum/ptt.tsv data/forum/dcard.tsv data/forum/gossip.tsv
& "$env:WINDIR\SysWOW64\WindowsPowerShell\v1.0\powershell.exe" -File shell\installer\resource-check.ps1 -Dll target\i686-pc-windows-msvc\release\zhuin_ffi.dll -Model build\model-0.15.1 -Work $env:TEMP\zrc -Fragment -FreeMB 400 -Rerank -Toneless
# 需在 VM／可重灌環境（會安裝並解除安裝輸入法）：
.\shell\installer\smoke-test.ps1 -Msi build\Zhuin-0.21.1.msi -UpgradeMsi <新版.msi>
```

## 尚待手動驗證

1. MSI 安裝、熱升級（舊 DLL 使用中時不跳 FilesInUse）、解除安裝：`smoke-test.ps1`。
2. TSF 實機：密碼／PIN 欄位不組字、`IS_PRIVATE` 不寫學習檔、URL／Email 欄位自動切英文再還原；Shift／Shift+空白在記事本、WPF、瀏覽器、開始搜尋中的行為一致。
3. 多螢幕 100% / 150% / 200% DPI 下的候選視窗與觸控鍵盤避讓；拔掉外接螢幕後鍵盤與懸浮球拉回可見區域。
4. 觸控鍵盤：單一實例、`Ctrl+Alt+K`、長按連發放開後不卡鍵、不搶焦點。
5. `/tour` 練習框試打後 `%APPDATA%\Zhuin` 學習檔不變；`/xray` 開啟並連續操作後 GDI Handles 不增長（含 P2-2 修正的實機確認）。
6. ~~Python 與 Rust `ZLM1` 分數對齊~~：已在桌機完成。NumPy 參考推論不需要 PyTorch；精確路徑（`ZHUIN_ZLM_FAST_INT8=0`）204 句最大差 **1.8e-5 nats**。預設的快速 `i8×i8` 路徑每句最多差約 0.6 nats，這是設計上的近似，準確率不變（PTT 2.67 vs 2.66）。
7. 用修正後的 P1-1 過濾器重新掃描筆電上的 `data/distill/shards`：步驟見 [LAPTOP_TASKS.md](LAPTOP_TASKS.md)（**唯一需要筆電的項目**）。
