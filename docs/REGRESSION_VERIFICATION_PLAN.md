# Zhuin 全模組迴歸驗證計畫（Regression Verification Plan）

> [!IMPORTANT]
> **目標**：針對目前專案版本（`v0.21.1`）涵蓋之五大類、共 20+ 個子模組制定系統化迴歸驗證計畫，除確認既有功能與準確率不退化外，特別針對 `v0.15`–`v0.21.1` 快速演進期間新增功能（`ZLM1` 純 Rust 推論、免聲調格圖、64 字前文、雙階段 `Ctrl+Alt+R` 救回、觸控鍵盤、X-Ray 透視室、WASM 離線沙盒）之**跨模組邊界與既有測試盲區**進行潛在問題挖掘。

---

## 驗證總覽與執行流程

```mermaid
flowchart LR
    P1["階段一：靜態與建置衛生檢查\n(Cargo / CMake / DLL 相依 / 授權)"] --> P2["階段二：核心引擎單元與模糊壓力驗證\n(zhuin-core 15 子模組 + 擴充 Fuzz)"]
    P2 --> P3["階段三：語言模型與演算法基準迴歸\n(N-gram + ZLM1 + 免聲調 + 中英混打)"]
    P3 --> P4["階段四：跨語言介面與記憶體安全驗證\n(zhuin-ffi / zhuin-wasm / zhuin-cli)"]
    P4 --> P5["階段五：Windows 外殼、UI 與安裝熱升級驗證\n(TSF / 設定 / 觸控鍵盤 / MSI / 沙盒)"]
    P5 --> P6["階段六：訓練與資料工具鏈稽核\n(tools/distill / newword / 零洩漏)"]
```

### 問題嚴重度分級（Severity）
| 等級 | 定義 | 處置標準 |
|---|---|---|
| **P0（致命阻斷）** | 宿主程式崩潰（Panic / Access Violation）、記憶體損毀、安裝或升級破壞系統元件（如 `explorer.exe`）、安裝目錄權限漏洞、密碼欄位外洩或記錄輸入 | 立即阻斷發佈，優先修復並補入回歸測試 |
| **P1（嚴重退化）** | 選字準確率退化超過門檻、游標 UTF-16 錯位（Emoji／擴充漢字）、特定架構（x86 / 沙盒 AppContainer）失效、記憶體洩漏、熱升級彈出檔案佔用提示 | 發佈前必須修復 |
| **P2（功能異常）** | 特定選項組合下候選清單／符號選單顯示異常、觸控鍵盤多螢幕 DPI 偏移、X-Ray 數值與實際組字不一致、WASM 離線包資產過期 | 排入當前小版本修復 |
| **P3（體驗與維護）** | 測試腳本漏檢新檔案、極端輸入下延遲偏高但未卡死、說明文字與實際預設值不符 | 記錄追蹤並更新腳本／文件 |

---

## 前期靜態盤點已發現之測試缺口（優先驗證熱點）

> [!WARNING]
> 在制定本計畫時，經比對現有原始碼與測試腳本，已識別出以下 **5 項既有測試尚未覆蓋的潛在風險點**，將於驗證過程中重點檢驗：
> 1. **Fuzz 隨機壓力測試（[fuzz.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/fuzz.rs)）覆蓋落後於 `0.16`–`0.21` 新功能**：`random_options` 尚未隨機切換 `toneless`、`numbers_first`、`select_to_word`、`emoji_unnumbered`、`tai`；主迴圈亦未注入 `reconvert`（含雙階段 ASCII 救回）、`set_context`（64 字前文）、`xray_json` 及開啟 `ZlmScorer` 下之狀態切換。
> 2. **MSI 冒煙測試（[smoke-test.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/smoke-test.ps1)）漏檢新元件**：檔案檢查清單尚未納入 `0.20` 新增之 `x64\zhuin_keyboard.exe`、`model\rerank\rerank.zlm` + `vocab.tsv` 以及 `0.21.1` 新增之 `licenses\*` 授權檔。
> 3. **資源與 32 位元碎片化檢查（[resource-check.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/resource-check.ps1)）未啟用 `ZLM1` 與免聲調模式**：目前僅以預設選項打 24 音節，未測試開啟 `rerank=1` + `toneless=1` 時在 32 位元 400 MB 碎片化位址空間下的載入成功率與逐鍵延遲。
> 4. **C ABI 選用符號向後／向前相容性（[zhuin.h](file:///e:/Compressed/Zhuin/Zhuin/shell/include/zhuin.h)）**：`ZHUIN_ABI_VERSION` 維持 `14`，但後續新增 `zhuin_session_cursor_word`、`zhuin_session_clear_history`、`zhuin_session_xray_json` 與多個 `zhuin_session_set_option` 名稱，需驗證熱升級新舊 DLL 混用過渡期的安全性。
> 5. **Web 離線打包腳本（[build_offline_demo.py](file:///e:/Compressed/Zhuin/Zhuin/tools/build_offline_demo.py)）模型路徑固定**：硬編碼指向 `build/model-0.15.1/rerank/`，需確認與最新 `0.21.0` 聯合 MRT 模型（`runs/student-mrt-joint-v2/best.zlm`）是否一致。

---

## 各模組詳細迴歸驗證計畫

### 模組群一：`zhuin-core` 核心引擎（15 個子模組）

#### 1.1 注音與鍵盤層：`bopomofo`、[keyboard.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/keyboard.rs)
* **潛在風險點**：
  * 順序打反自動修正（如 `us3` → ㄋㄧˇ）與一聲空白結尾英文單字之邊界衝突。
  * 前置輕聲（`7a8`）與後置輕聲（`a87`）在組字、刪除單一按鍵（Backspace）時之音節狀態還原。
  * 非法注音組合（僅介音＋韻母但無對應漢字、或重複聲母）於一般模式與免聲調模式下的切分行為。
* **驗證方法**：
  * 執行單元測試：`cargo test --release -p zhuin-core bopomofo keyboard`
  * 針對全部 37 個注音符號 × 5 種聲調進行窮舉編解碼往返（Round-trip）與畸形位元組（`0xFFFF`）防呆測試。
* **通過標準**：100% 合法音節無損往返；任何非法按鍵序列不觸發陣列越界或 Panic。

#### 1.2 詞庫、二進位模型與雜湊層：[lexicon.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/lexicon.rs)、[lm.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/lm.rs)、[model.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/model.rs)、[fxhash.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/fxhash.rs)
* **潛在風險點**：
  * 損毀、截斷或惡意構造之 `model.bin`（`ZHN3` 標頭溢位、`u64::MAX` 長度、`NaN`/`Inf` 詞頻、`ZLM2` 位移越界）是否造成 OOM 或未定義行為。
  * 自訂詞（`add_user_word` / `retain_user_words`）動態增刪後，內建網路詞（`net_words.tsv` 188 詞）與多音字詞條權重是否遭污染或殘留幽靈索引。
  * 罕用字（`list-only`，含 Unicode Ext-B 四位元組字元）是否誤入自動整句選字候選池。
* **驗證方法**：
  * 執行 [audit_regressions.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/audit_regressions.rs)、[sample_model.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/sample_model.rs) 及 `audit_builtin` 範例：`cargo run --release -p zhuin-core --example audit_builtin -- build/model-0.15.1`
  * 對 `model.bin` 隨機翻轉位元（Bit-flip）與截斷檔案尾端進行負向載入測試。
* **通過標準**：損毀模型一律回傳 `io::Error`、零 Panic；內建詞稽核無同音退化衝突；自訂詞增刪前後基準轉換結果完全一致。

#### 1.3 神經網路重排層：[zlm.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/zlm.rs)、[rerank.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/rerank.rs)
* **潛在風險點**：
  * **增量 KV Cache 一致性**：逐音節打字、游標左移修改中間詞、退格刪除、或帶入 64 字長前文（觸發 `max_seq_len` 視窗滑動截斷）時，增量前綴 KV Cache 算出的分數是否與整句從頭冷重算（Cold pass）存在偏差。
  * **SIMD 指令集數值一致性**：AVX2 快速 `i8 × i8` 路徑（預設）與精確 `f32 × i8`（`ZHUIN_ZLM_FAST_INT8=0`）及無 AVX2 標量路徑之分數誤差是否導致排名異常翻轉或整數溢位（`_mm256_maddubs_epi16` 飽和問題）。
  * **保護機制失效風險**：自訂詞彙、使用者剛手動改選鎖定（Pinned）的詞、或內建保護詞是否被 `ZLM1` 重排覆寫。
* **驗證方法**：
  * 撰寫／執行增量快取對帳測試：對隨機 500 句長短句（含 >64 字前文與中段編輯），逐鍵比對 `cached score` vs `fresh ZlmScorer score`（容許誤差 `< 1e-5`）。
  * 分別在預設與 `ZHUIN_ZLM_FAST_INT8=0` 下執行 `zlm_bench` 與論壇集評測比對。
  * 測試損毀／未 64-byte 對齊之 `.zlm` 權重與缺漏 token 之 `vocab.tsv` 載入防護。
* **通過標準**：增量快取與冷計算分數 100% 一致；保護詞與鎖定詞 0 次被覆寫；逐鍵增量推論中位數 `< 5 ms`（x64）／`< 8 ms`（x86）。

#### 1.4 整句與免聲調解碼核心：[engine.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/engine.rs)
* **潛在風險點**：
  * **免打聲調模式（`toneless`）格圖爆炸與最壞延遲**：連續輸入 40 個無聲調符號（尤其全為可身兼聲母／韻母／多音節切分之高歧義鍵碼，且同時開啟模糊音 `fuzzy_*` 與相鄰鍵／多按鍵容錯 `typo`）時，Lattice 節點與 Beam Search 耗時是否飆升超過互動門檻（`> 50 ms`）。
  * 補按聲調鍵或空白鍵鎖定單一音節邊界時，前後未鎖定區段之跨音節切分是否正確收斂。
  * 個人學習紀錄（`user.tsv` bigram、`picks.tsv`、`last_choice.tsv`）在累積上限（3 萬／2 萬筆）壓縮前後之排序穩定性。
* **驗證方法**：
  * 執行 [toneless.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/toneless.rs)、[light_tone.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/light_tone.rs)。
  * 構造極端高歧義無聲調長句（開滿 4 組模糊音＋容錯＋`ZLM1` Top-8 重排）量測單步最壞延遲。
* **通過標準**：最壞單鍵延遲 `< 50 ms`；免聲調回歸集與口語集無退化；學習檔壓縮前後高頻偏好不遺失。

#### 1.5 輸入工作階段狀態機：[session.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/session.rs)
* **潛在風險點**：
  * **UTF-16 游標與選取範圍錯位**：Windows TSF 以 UTF-16 code units 計數，當組字區同時混有一般漢字（1 unit）、擴充 B 區罕用字（2 units）與彩色複合 Emoji（ZWJ 序列，多個 units）時，`cursor_utf16()`、`selection()`、`cursor_word()` 是否精準對齊，避免切半 Surrogate Pair 造成宿主程式崩潰。
  * **`0.21.1` 雙階段 `Ctrl+Alt+R` 忘切英文救回邊界**：大小寫夾雜（`iPhone`、Caps Lock `SU3CL3`）、含數字與標點、純英文單字（`hello`、`function`）不誤救、Esc 取消完整還原原始 ASCII 字串、超過 120 字元上限之截斷處理。
  * **動態切換選項一致性**：候選清單、6×6 符號表格或右鍵動作選單開啟期間，即時切換 `per_page`、`emoji_unnumbered`、`toneless`、`simplified`、`full_width` 時，`page()` 與 `selected()` 不越界。
  * **`Shift + ←/→` 選取加詞（`select_to_word`）**：多音字讀音對齊、混有英文／標點時拒絕加入、上限 12 字限制。
* **驗證方法**：
  * 執行既有 [session.rs 整合測試](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/session.rs)。
  * **擴充 [fuzz.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/tests/fuzz.rs)**：將 `toneless`、`numbers_first`、`select_to_word`、`emoji_unnumbered`、`tai`、模糊音與 `reconvert`、`set_context`、`xray_json`、`Shift+Left/Right` 納入隨機操作，搭配真實模型跑 `12 seeds × 100,000 steps`（共 120 萬步）。
* **通過標準**：120 萬步隨機壓力測試 0 Panic、游標與 UTF-16 長度不變量 100% 成立、單步耗時無異常尖峰。

#### 1.6 中英混打、Emoji、簡繁轉換、訓練與評測模組：[english.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/english.rs)、[emoji.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/emoji.rs)、[t2s.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/t2s.rs)、[train.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/train.rs)、[eval.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/src/eval.rs)
* **潛在風險點**：
  * 中英混打與免聲調模式互斥邏輯：開啟 `toneless` 時純小寫必須走注音、但 `Shift+字母` 開頭（如 `MacBook`）仍須正確保留英文大小寫並能接續中文音節。
  * 漏聲調中文補救（`sucl3` → 你好）是否誤傷詞典外新興英文技術詞（如 `starlink`, `pydantic`, `duckdb`）。
  * `tai=true/false`（台／臺）與 `simplified=true`（繁轉簡）同時開啟時，候選清單是否出現重複詞條（如兩個「台湾」）。
* **驗證方法**：
  * 執行 `zhuin eval-mixed` 跑完整 [mixed_english.tsv](file:///e:/Compressed/Zhuin/Zhuin/data/regress/mixed_english.tsv)、英文 4.6 萬詞保留率與純中文誤判率測試。
  * 驗證 `tai × simplified × emoji` 交叉組合下候選清單去重（Deduplication）正確性。
* **通過標準**：[mixed_english.tsv](file:///e:/Compressed/Zhuin/Zhuin/data/regress/mixed_english.tsv) 維持 `≥ 99.69%`（325/326）、純中文測試集 **0 誤判為英文**、候選清單無重複字串。

---

### 模組群二：語言模型與演算法基準迴歸（Benchmark Gate）

針對交付模型（`build/model-0.15.1` ＋ 聯合 MRT `ZLM1`）在 [data/regress/](file:///e:/Compressed/Zhuin/Zhuin/data/regress) 與 [data/forum/](file:///e:/Compressed/Zhuin/Zhuin/data/forum) 執行端到端準確率守門驗證（對標 [docs/BASELINE.md](file:///e:/Compressed/Zhuin/Zhuin/docs/BASELINE.md)）：

| 測試集 | 驗證模式 | 迴歸通過門檻（每百字選字次數 / 準確率） |
|---|---|---|
| `data/regress/{colloquial,own_tone,net_terms}.tsv` | 一般大千（含 `ZLM1`、`--tai`） | **0 退化**（維持既有基準 100% 通過率） |
| `data/forum/ptt.tsv` | 一般大千＋`ZLM1` | 每百字選字 `≤ 2.73`（0.21 聯合 MRT 基準 `2.67`） |
| `data/forum/gossip.tsv` | 一般大千＋`ZLM1` | 每百字選字 `≤ 2.98`（0.21 聯合 MRT 基準 `2.94`） |
| `data/forum/dcard.tsv` | 一般大千＋`ZLM1` | 每百字選字 `≤ 1.61`（0.21 聯合 MRT 基準 `1.57`） |
| `data/forum/{dcard,ptt}.tsv` | `--toneless-stream` 無空白免聲調 | Dcard 字準確率 `≥ 93.9%`（選字 `≤ 3.76`）；PTT 字準確率 `≥ 92.1%`（選字 `≤ 5.04`） |
| 長句續打 64 字前文（`context_eval`） | [context_eval.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-core/examples/context_eval.rs) | 開啟 64 字前文相較無前文選字次數穩定下降、無負向退化 |

---

### 模組群三：跨介面模組（`zhuin-ffi`、`zhuin-wasm`、`zhuin-cli`）

#### 3.1 `zhuin-ffi`（[crates/zhuin-ffi/src/lib.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-ffi/src/lib.rs) & [zhuin.h](file:///e:/Compressed/Zhuin/Zhuin/shell/include/zhuin.h)）
* **潛在風險點**：
  * 空指標（`NULL`）、非 UTF-8 壞位元組、內嵌 NUL、超大索引（`UINT32_MAX`）傳入每一個 `extern "C"` 函式時之 `catch_unwind` 防護完整性。
  * 返回指標生命週期契約：`zhuin_session_preedit`、`zhuin_session_commit`、`zhuin_session_xray_json` 在連續呼叫與 `session_free` 前後是否無懸空指標（Use-after-free）。
  * 多行程競爭寫入 `%APPDATA%\Zhuin\{user,picks,last_choice}.tsv`：當一個行程佔用 `Local\ZhuinUserDataLock` 或檔案被防毒軟體短暫鎖定時，`retry_*` 緩衝區是否正確保留並在下次釋放，且不破壞 TSV 行格式。
  * 沙盒唯讀環境（AppContainer 僅可讀 `user_words.tsv`、不可寫學習檔）：開啟與打字送出時是否安靜略過寫入失敗而不卡頓（無 2 秒 Mutex 超時阻塞）。
* **驗證方法**：
  * 執行 `cargo test --release -p zhuin-ffi` 並檢查是否涵蓋 `0.16`–`0.21` 新增之 `zhuin_session_cursor_word`、`zhuin_session_clear_history`、`zhuin_session_xray_json`。
  * 多行程壓力測試：同時啟動 8 個背景測試行程高頻呼叫 `zhuin_open` / 送出句子 / `zhuin_reload_learning` 持續 10 秒，事後驗證學習檔無亂碼或截斷行。
  * `dumpbin /dependents` 驗證 x64 / x86 `zhuin_ffi.dll` 僅依賴 Windows 系統 DLL（無 `vcruntime*.dll` / `ucrtbase.dll` 外部依賴）。

#### 3.2 `zhuin-wasm` 與 `web/` 離線沙盒（[crates/zhuin-wasm/src/lib.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-wasm/src/lib.rs)、[web/index.html](file:///e:/Compressed/Zhuin/Zhuin/web/index.html)）
* **潛在風險點**：
  * JS ⇄ WASM 透過 `alloc` / `dealloc` 傳遞字串與模型緩衝區時，是否存在記憶體洩漏（Memory Leak）或長度計算錯誤（UTF-8 位元組長 vs JS UTF-16 `string.length`）。
  * `web/zhuin-demo-offline.html` 在無網路、`file://` 協定下直接雙擊開啟時，`DecompressionStream('gzip')` 解壓、大千試打、免聲調開關與 X-Ray 面板是否完整運作且 `0` 外部網路請求。
  * 內嵌資產版本同步檢查：確認 `web/zhuin-demo-offline.html` 內嵌之 WASM 與 `ZLM1` 權重是否對應當前 `0.21.1` 程式碼與最新聯合 MRT 模型。
* **驗證方法**：
  * 重新編譯 `cargo build --release --target wasm32-unknown-unknown -p zhuin-wasm`，檢查產物大小與匯出符號。
  * 透過無頭瀏覽器／本地腳本載入 `web/zhuin-demo-offline.html`，連續模擬輸入 5,000 次按鍵並讀取 X-Ray JSON，監控 Console 錯誤數與 WASM `memory.buffer.byteLength` 增長量。
* **通過標準**：Console 0 錯誤、0 外部請求、5,000 次互動後 WASM 堆積記憶體無持續線性成長。

#### 3.3 `zhuin-cli`（[crates/zhuin-cli/src/main.rs](file:///e:/Compressed/Zhuin/Zhuin/crates/zhuin-cli/src/main.rs)）
* **潛在風險點**：`prune` 剪枝後產出之精簡模型（`web-model.bin`）是否導致常見詞遺失或二進位對齊錯誤；命令列旗標組合（如 `--toneless` + `--rerank`、缺參數錯誤退出碼）是否符合預期。
* **驗證方法**：以 `data/sample` 跑完 `train` → `prune` → `load_model_bytes` → `convert` → `candidates` → `eval` 全流程冒煙驗證。

---

### 模組群四：Windows TSF 外殼、桌面應用與安裝器（`shell/`）

#### 4.1 `zhuin_tip.dll` — TSF 文字服務與候選視窗（x64 / x86）
* **關鍵檔案**：[text_service.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/text_service.cpp)、[engine_host.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/engine_host.cpp)、[candidate_window.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/candidate_window.cpp)、[lang_bar.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/lang_bar.cpp)、[ui_element.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/ui_element.cpp)
* **潛在風險點**：
  * **OnTestKeyDown / OnKeyDown 一致性**：WPF / XAML 僅轉送測試階段宣稱吃下的按鍵，單按 `Shift` 切換中英、`Shift+空白` 切換全半形、括號配對在傳統編輯框（記事本 Edit / RichEdit）、WPF TextBox、瀏覽器與開始搜尋中是否一致且不連跳兩次。
  * **隱私與安全欄位隔離**：
    * 密碼／PIN 欄位（`IS_PASSWORD` / `IS_NUMERICPIN`）：完全不組字、不讀取前文、切換進入時呼叫 `clear_history` 清除上下文。
    * 私密欄位（`IS_PRIVATE`，如瀏覽器無痕視窗、導覽練習框）：可正常組字與神經網路選字，但**絕不寫入** `user.tsv`、`picks.tsv`、`last_choice.tsv`。
    * 網址／Email 欄位（`IS_URL` / `IS_EMAIL_*`）：自動暫切英文，離開欄位後精準恢復該程式原本的中英狀態（不污染 `app_modes.tsv`）。
  * **32 位元與沙盒 AppContainer 穩定性**：x86 行程在碎片化位址空間（`400 MB` 邊界）開啟 `ZLM1` 之優雅降級（不足時退回普通鍵盤而不崩潰）；開始搜尋（AppContainer）讀取 `settings.ini`、`user_words.tsv` 與載入 `rerank.zlm` 權限。
  * **多螢幕 DPI 與視窗邊界**：跨 100% / 150% / 200% 螢幕拖曳視窗時，候選視窗字體縮放、螢幕邊緣防裁切、以及與浮動觸控鍵盤同時顯示時之自動避讓（防遮擋）座標計算。
* **驗證方法**：
  * 執行並擴充 [typing-test.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/typing-test.ps1) 與 [resource-check.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/resource-check.ps1)（補上 `rerank=1` 與 `toneless=1` 測試案例，並測試密碼框／URL 框 InputScope 與 `Ctrl+Alt+R` 英文救回）。
  * `dumpbin /dependents` 檢查 x64 / x86 `zhuin_tip.dll` 靜態 CRT 連結（零 VC++ Redistributable 相依）。

#### 4.2 `zhuin_settings.exe` — 設定程式、互動上手導覽（`/tour`）與 X-Ray 透視室（`/xray`）
* **關鍵檔案**：[settings_app.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/settings_app.cpp)、[settings_ui.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/settings_ui.cpp)、[tour_ui.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/tour_ui.cpp)、[xray_window.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/xray_window.cpp)、[help.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/help.cpp)
* **潛在風險點**：
  * **設定讀寫往返（INI Round-trip）**：9 個分頁全部開關與滑桿寫入 `settings.ini` 後，C++ `Settings` 結構體與傳遞給 `zhuin_ffi` 之選項是否 100% 對齊（無漏傳或預設值相反）。
  * **互動上手導覽（`/tour`）**：7 步切換、深淺色與 Mica 材質切換、內嵌 RichEdit 練習框是否確實標記 `IS_PRIVATE`（試打後檢查 `%APPDATA%\Zhuin` 學習檔修改時間與內容不變）、隨時按 `Esc` 關閉不殘留背景行程。
  * **AI 決策透視室（`/xray`）**：尚未安裝或模型路徑異常時之錯誤提示（不崩潰）；連續快速輸入與切換範例句時 GDI / Direct2D 物件數（GDI Handles）不洩漏。
  * **備份匯出／匯入與詞彙匯入**：UTF-8（有無 BOM）、UTF-16 LE、Big5 詞彙檔匯入解析；匯入備份前自動建立 `before-import` 備份。
  * **系統維護指令安全（`/retire`、`/after-install`）**：符號連結（Junction）防跟隨刪除、絕不重啟 `explorer.exe`、`msiexec.exe` 與系統目錄程式。

#### 4.3 `zhuin_keyboard.exe` — 自訂浮動觸控鍵盤
* **關鍵檔案**：[keyboard_app.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/keyboard_app.cpp)、[keyboard_window.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/keyboard_window.cpp)、[keyboard_layout.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/src/keyboard_layout.cpp)、[keyboard_ipc.h](file:///e:/Compressed/Zhuin/Zhuin/shell/src/keyboard_ipc.h)
* **潛在風險點**：
  * **單一實例與 IPC 同步**：重複啟動 `zhuin_keyboard.exe`、`Ctrl+Alt+K` 切換、工作列選單呼叫、以及設定頁更改主題／透明度／大小（70%–150%）時，`Local\ZhuinTouchKeyboard` Mutex 與 `MsgTouchKeyboardCmd` / `MsgTouchKeyboardSync` 是否可靠同步且無殭屍行程。
  * **永不搶焦點與長按連發**：點擊鍵帽、展開完整版面、長按滑動選變化符號、或長按 `Backspace`／方向鍵時，前景輸入框焦點不得遺失；手指／滑鼠移出視窗放開時，連發 Timer 與按鍵氣泡預覽必須確實清除（無卡鍵現象）。
  * **密碼欄位與懸浮球（FAB）**：焦點進入密碼欄位（`kKbStateSecure`）時之狀態同步；螢幕解析度變更或拔除外接螢幕後，記住的鍵盤／懸浮球座標若落在螢幕外，啟動時是否自動拉回可見工作區（Work Area Clamping）。

#### 4.4 `zhuin_candidate_preview.exe` 與 MSI 安裝／熱升級管線
* **關鍵檔案**：[candidate_preview.cpp](file:///e:/Compressed/Zhuin/Zhuin/shell/tools/candidate_preview.cpp)、[Zhuin.wxs](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/Zhuin.wxs)、[build-msi.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/build-msi.ps1)、[smoke-test.ps1](file:///e:/Compressed/Zhuin/Zhuin/shell/installer/smoke-test.ps1)
* **潛在風險點**：
  * 安裝目錄 ACL 權限（一般使用者與 AppContainer 絕對不可寫入，防止透過 IME 注入提權；AppContainer 具備讀取權限）。
  * 升級安裝時（舊版 `zhuin_tip.dll`、`zhuin_ffi.dll`、`model.bin`、`rerank.zlm`、`zhuin_keyboard.exe` 正在執行中），不跳出 FilesInUse 對話框、新開視窗與既有視窗切換焦點後平滑切換至新版引擎。
  * 完整授權合規打包：`licenses\` 下 5 份授權聲明（`LICENSE.txt`、`THIRD_PARTY_NOTICES.txt`、`emoji_LICENSE.txt`、`english_LICENSE.txt`、`opencc_LICENSE.txt`）完整隨 MSI 安裝。

---

### 模組群五：模型蒸餾、新詞挖掘與語料工具鏈（`tools/`）

#### 5.1 `tools/distill/`（蒸餾與聯合 MRT 訓練管線）
* **關鍵檔案**：[prepare_data.py](file:///e:/Compressed/Zhuin/Zhuin/tools/distill/prepare_data.py)、[model.py](file:///e:/Compressed/Zhuin/Zhuin/tools/distill/model.py)、[train_distill.py](file:///e:/Compressed/Zhuin/Zhuin/tools/distill/train_distill.py)、[train_mrt.py](file:///e:/Compressed/Zhuin/Zhuin/tools/distill/train_mrt.py)、[eval_student.py](file:///e:/Compressed/Zhuin/Zhuin/tools/distill/eval_student.py)
* **潛在風險點**：
  * **測試集資料洩漏（Data Leakage）**：`prepare_data.py` 的過濾邏輯是否完整涵蓋所有 `data/forum/*.tsv` 與 `data/regress/*.tsv`（含全半形／台臺正規化後之子句比對）。
  * **PyTorch `.zlm` 匯出與 Rust `zlm.rs` 推論對齊**：Python 端 NumPy int8 參考推論（`eval_student.py --zlm`）與 Rust 端 `ZlmScorer` 對同一批句子的 log-prob 輸出是否一致。
* **驗證方法**：
  * 撰寫輕量 Python 測試驗證 `prepare_data.py` 洩漏過濾器能 100% 攔截測試集原句與正規化變體。
  * 抽樣 20 句測試句，比對 Python `eval_student.py --zlm` 與 Rust `ZlmScorer`（`ZHUIN_ZLM_FAST_INT8=0`）輸出之句子分數。

#### 5.2 `tools/newword/` 與 `tools/*.py` 資料處理腳本
* **關鍵檔案**：[tools/newword/src/main.rs](file:///e:/Compressed/Zhuin/Zhuin/tools/newword/src/main.rs)、`tools/build_*.py`、[make_installer_rtf.py](file:///e:/Compressed/Zhuin/Zhuin/tools/make_installer_rtf.py)
* **潛在風險點**：
  * `tools/newword` 為獨立 Cargo Workspace（非根目錄成員），主 CI `cargo test --workspace` 不會編譯它，可能因依賴或語法變更而腐化（Bit-rot）；另外 `main.rs` 參數不足時直接 `args[1]` 索引會 Panic。
  * Python 腳本在 Python 3.14 環境下是否有語法警告（如無效跳脫字元 `SyntaxWarning`）或編碼預設值（Windows CP950 vs UTF-8）問題。
* **驗證方法**：
  * 執行 `cargo check --manifest-path tools/newword/Cargo.toml --release` 並以小型語料測試執行。
  * 執行 `python -W error -m py_compile tools/*.py tools/distill/*.py` 檢查所有 Python 腳本零語法與跳脫警告，並稽核檔案開啟是否明確指定 `encoding="utf-8"`。

---

## 建議執行順序與產出物

確認本計畫後，可依下列 **6 個執行步驟** 逐步自動化驗證，並將實測結果與發現之問題清單彙整輸出為驗證報告（`docs/REGRESSION_REPORT.md`）：

1. **步驟 1 — 靜態編譯、依賴與腳本語法健檢**：編譯 Rust 全 Workspace（含 x64 / x86 / wasm32 與獨立 crate `tools/newword`）、CMake x64 / x86 四大目標、檢查 DLL 系統相依性與全專案 Python `py_compile` 零警告檢查。
2. **步驟 2 — 核心單元測試與擴充 Fuzz 壓力驗證**：執行既有 165+ 項測試，並針對測試盲區補強測試（`ZLM1` 增量 KV Cache 對帳、UTF-16 擴充漢字／Emoji 游標對齊、全選項開啟＋`reconvert`＋`xray_json` 高強度隨機 Fuzz）。
3. **步驟 3 — 真實模型準確率與效能基準守門**：使用本機真實模型與 `ZLM1` 執行論壇集（PTT / 八卦 / Dcard）、回歸集、免聲調串流與中英混打全量評測，核對分數與最壞延遲。
4. **步驟 4 — C ABI 併發、32 位元碎片化與 WASM 離線沙盒驗證**：驗證多行程檔案鎖競爭、x86 400 MB 碎片化位址空間（開啟 `ZLM1`）、以及 `web/zhuin-demo-offline.html` 模型同步性與 WASM 記憶體穩定度。
5. **步驟 5 — Windows 外殼、設定／導覽／X-Ray／觸控鍵盤與 MSI 驗證**：執行 `zhuin_candidate_preview` 渲染測試、檢查設定 INI 往返、螢幕外座標防護、更新並執行 MSI 冒煙／安全權限／熱升級測試。
6. **步驟 6 — 彙整潛在問題清單與修復建議報告**：依 P0–P3 分級產出完整驗證結果報告，並針對發現之缺陷提供具體修補方案。
