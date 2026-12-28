# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Zhuin 是 Windows 注音輸入法（大千鍵盤、整句自動選字），目標是「輸入準確性、最少選字次數」。使用者文件、版本說明用繁體中文；程式碼註解、識別字與 commit 標題用英文。

## 常用指令

```bash
cargo test --workspace --release                                   # 全部測試（CI 在 Ubuntu 與 Windows 跑 debug 版）
cargo test --release -p zhuin-core --test session                  # 單一測試檔（crates/zhuin-core/tests/session.rs）
cargo test --release -p zhuin-core --test session plan_b_numbers   # 單一測試（名稱子字串）
cargo build --release -p zhuin-cli                                 # target/release/zhuin(.exe)
```

- 沒有 lint／format 設定，CI 只跑 `cargo test`；程式碼行寬超過 rustfmt 預設，不要整檔 `cargo fmt`。
- 測試用 `data/sample/` 的小模型（或測試檔內嵌的詞庫），分數門檻的行為與真實模型可能不同。設 `ZHUIN_MODEL=<含 model.bin 的資料夾>` 會讓 `fuzz.rs` 與 `session.rs` 的部分測試改用真實模型。
- 模型不在版本庫裡。裝過 Zhuin 的電腦可直接用 `C:/Program Files/Zhuin/<版本>/model`（`rerank/` 子資料夾是神經網路模型）。

除錯按鍵行為時，用 `sim` 逐鍵印出組字區（`4` 等聲調鍵與一聲的空白都要打出來，按鍵請加引號）：

```bash
cargo run --release -p zhuin-core --example sim -- <model資料夾> "su3cl3" "10ek4"
RERANK=<model資料夾>/rerank cargo run --release -p zhuin-core --example sim -- <model資料夾> "su3cl3"   # 加上神經網路重排
```

評測（改動選字或中英數字判斷時，前後各跑一次比較）：

```bash
target/release/zhuin eval --model <model> --test data/forum/ptt.tsv                # 另有 gossip.tsv、dcard.tsv；--toneless-stream 測免打聲調
target/release/zhuin eval-mixed --model <model> --test data/regress/mixed_english.tsv --zh-test data/forum/ptt.tsv --verbose
```

`mixed_english.tsv` 是逐條規則的回歸測試，接近滿分不代表「英數後接中文」沒問題（詞庫外英文、英文＋數字後接數字鍵開頭的音節幾乎沒有涵蓋）；改這類規則時另跑 `--after-english data/forum/<集>.tsv`（多種英數前文 × 句首 1–6 個音節；權重用 ptt 調、另兩集驗收）。`--en-words` 加三份 `--zh-test` 約需兩分鐘，可分開同時跑。

逐鍵延遲用 `examples/toneless_latency.rs`、`long_latency.rs`、`context_latency.rs` 量（要真實模型）。這些範例直接呼叫 `Session`，不經過外殼；外殼 `EngineHost::Sync` 在每鍵前還會呼叫 `set_learning`，所以每鍵都會呼叫的引擎設定值沒變時不可呼叫 `bump_gen`，否則所有解碼快取失效而範例量不出來。

`data/sample/test.tsv` 與訓練語料重疊，不能當準確率。各版數字與量測方式記在 `docs/BASELINE.md`；模型訓練流程見 `docs/DATA.md`、`tools/distill/README.md`。

Windows 外殼與 MSI（需要 MSVC、CMake、.NET SDK；WiX 由腳本安裝）：

```powershell
cmake -S shell -B build/x64 -A x64; cmake --build build/x64 --config Release
./shell/installer/build-release.ps1 -Model <model資料夾> -Version <a.b.c> -Out Zhuin-<a.b.c>.msi   # x64+x86 引擎、外殼、MSI 一次完成
```

## 架構

```
應用程式 ─TSF─▶ zhuin_tip.dll（shell/，C++）─LoadLibrary + C ABI─▶ zhuin_ffi.dll（crates/zhuin-ffi）─▶ zhuin-core
```

**所有輸入與編輯邏輯都在 `zhuin-core` 的 `Session`**（不依賴 Windows，可在 Linux 測試）；C++ 外殼只做按鍵轉譯、讀前後文與畫面。`zhuin-cli`、`zhuin-wasm`（`web/` 試打頁）也是包同一個核心，所以行為問題幾乎都該在 `zhuin-core` 重現與修正。

### 一次按鍵的流程（`crates/zhuin-core/src/session.rs`）

`handle_key` → 先給開著的選單（候選、符號、聯想…）→ `dispatch_normal` → `refresh`／`render`。

- 緩衝區是 `items: Vec<Item>`：`Syl`（一個音節的**原始按鍵**，如 `"su3"`）、`Sym`（免打聲調模式的單一注音鍵）、`Eng`（英文**和數字**）、`Punct`；未完成的按鍵在 `pending`。使用者選過的字是 `pins`，被轉換掉的原始按鍵留在 `raw_keys` 供 ↓ 清單還原。改動 `items` 時要同步呼叫 `pins_insert`／`pins_remove`。
- 大千鍵盤的數字列同時是注音（1ㄅ 2ㄉ 5ㄓ 8ㄚ 9ㄞ 0ㄢ）與聲調（3 4 6 7），所以「注音／英文／數字」是逐鍵猜測、事後改判的，分散在三處：
  1. `type_key`：按鍵無法構成一個音節時，`pending` 轉成 `Item::Eng`（`to_english`／`to_number`）；關閉中英混打時則直接切成新音節（數字＋量詞改由 `number_before_measure` 處理；`7` 當輕聲前綴或數字由 `seven_before_measure` 判斷，兩種模式都會經過）。
  2. `dispatch_english`：正在打 `Eng` 時，聲調鍵或空白觸發改判。順序是：代碼／3 位以上數字（`code_head`）→ 數字＋量詞（`number_measure_split`，`10ek4`＝10個）→ 重複鍵與多按鄰鍵 → 漏聲調救回（`rescue_missed_tone`，整串變中文）→ 只切出最後一個音節（`trailing_syllable_start`、一聲用 `first_tone_split`）。**先成立者勝**，調整規則時要看前面的步驟會不會先攔截。之後每完成一個音節，`settle_english_tail` 會把英文與後面最多 4 個音節的按鍵重切一次（`english_head_score`＋語言模型分數最高者），所以 `carplay103` 再打 `1p3` 會變「carplay版本」；非打字按鍵或開清單（`eng_tail = None`）後不再重切。
  3. `dispatch_normal` 的空白分支與 `finalize_pending_or_number`（Enter、方向鍵、標點）：決定剩下的 `pending` 是數字還是注音。
- 免打聲調模式的按鍵處理走另一條路（`type_key_toneless`、`space_toneless`），一般模式的修正通常要另外檢查這條路。引擎端只有建格點不同（`build_stream_nodes`、`matches_at_stream`）；使用者詞、釘選、搜尋與重排兩種模式共用。

### 轉換（`engine.rs`、`lm.rs`、`rerank.rs`、`zlm.rs`）

`render` 把連續的 `Syl` 交給 `Engine::convert_best_in_context`：詞庫比對成 lattice（未打聲調、輕聲、模糊音、鄰鍵錯打以扣分方式比對）→ 三連語言模型 beam search → 有載入模型時由 `ZlmScorer`（純 Rust int8，`rerank.zlm`）重排 n-best。`Eng` 與 `Punct` 會切斷音節串；前面是數字時（`item_is_number`）串首的 `MEASURE_WORDS` 加分。`render` 會重用輸入沒變的片段，新增會影響結果的引擎狀態時要納入 `EngineRenderSig`。

`load_model` 另外套用 `crates/zhuin-core/data/` 的內嵌詞表（`net_words.tsv`、`extra_readings.tsv`、`demoted_readings.tsv`），改這些檔不需重新訓練。Cargo feature `rerank` 只是舊版 GPT2 ONNX 後備，使用 ZLM1 不需要它。

### 跨層改動

- **新增開關**：`session::Options`（或 `engine::Options`）→ `zhuin-ffi/src/lib.rs` 以名稱設定選項的 `match` → `shell/include/zhuin.h` 註解 → `shell/src/engine_host.cpp` → `settings.h`（欄位與預設值）／`settings.cpp` 的 `VisitSettings`（`settings.ini` 鍵，讀寫共用一張表）→ `settings_ui.cpp`（有些也在 `tour_ui.cpp`）。可拿 `numbers_first` 全域搜尋當範本。核心的預設值與外殼的預設值可以不同。
- **C ABI**：不相容的改動要把 `zhuin.h` 的 `ZHUIN_ABI_VERSION` 與 `zhuin-ffi` 的 `zhuin_abi_version()` 一起加一；版本不符外殼會拒絕載入引擎。同一引擎及其 session 的所有呼叫必須由呼叫端序列化。
- DLL 會被載入任意程式（含 32 位元與沙盒程式）：CRT 靜態連結、不連網，並注意記憶體與每鍵延遲（見 `docs/RESOURCES.md`）。
- **線上更新**：只有 `zhuin_update.exe`（`shell/src/update_app.cpp`、`update_net.cpp`）可以連網，CI 會檢查其他檔案沒有匯入網路 DLL；不需網路的規則（簽章、版本、到期、工作排程）在 `update_core.cpp`，與設定程式共用。使用者沒有同意就不能有任何連線。設定存在獨立的 `update.ini`，不要併入 `settings.ini`。改動後跑 `build/x64/Release/zhuin_update_tests.exe`，以及 `python shell/tests/update_e2e.py build/x64/Release/zhuin_update_test.exe`（目標 `zhuin_update_test` 要另外建置，它可用環境變數換掉伺服器與公鑰，不可隨附安裝）。真正安裝的測試 `shell/installer/update-test.ps1`、`smoke-test.ps1` 會改動系統，只在 CI 執行。
- **版本號**：`shell/src/zhuin.rc`（四段；更新程式比較這個，同版重建要加大第四段）與 `docs/RELEASE_NOTES.md`（最上面新增一節）；MSI 版本由 `-Version` 傳入，升級必須變大。使用者看得到的行為寫在 `README.md`，外殼實作、安裝程式與限制寫在 `shell/README.md`。
