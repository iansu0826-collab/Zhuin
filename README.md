# Zhuin（注音）

以「輸入準確性、最少選字次數」為目標的 Windows 注音輸入法。

架構：**Rust 引擎（跨平台、可量測）＋ 薄的 C++ TSF 殼**，兩者以 C ABI（`zhuin_ffi.dll`）連接。

## 下載安裝

到 [Releases](https://github.com/iansu0826-collab/Zhuin/releases/latest) 下載最新的 `Zhuin-<版本>.msi`（單一檔案，含模型），雙擊安裝後登出再登入，
再到「設定 > 時間與語言 > 語言與地區 > 中文（臺灣）> 鍵盤選項 > 新增鍵盤」加入「注音 (Zhuin)」。
功能與快速鍵見 [shell/README.md](shell/README.md)。

解除安裝：開始功能表 > Zhuin > Uninstall Zhuin、設定程式的「解除安裝 Zhuin…」按鈕，或 Windows 設定 > 應用程式；使用者資料 `%APPDATA%\Zhuin` 會保留。

## 目前進度

| 元件 | 狀態 |
|---|---|
| 注音音節解析、大千鍵盤映射（`bopomofo.rs`、`keyboard.rs`） | ✅ |
| 詞庫（讀音→詞、計數）與最大匹配斷詞 | ✅ |
| 詞級 trigram 語言模型（內插式 Kneser–Ney 平滑，可剪除低頻 trigram） | ✅ |
| 整句轉換：詞網格 + beam search，輸出 n-best | ✅ |
| 聲調可省略（未輸入聲調則任何聲調皆可匹配） | ✅ |
| 使用者學習（選字後提高該詞與前後文權重，可存檔） | ✅ 初版 |
| 語料訓練 CLI（`zhuin train`），輸出 TSV 與二進位 `model.bin`（載入時優先使用） | ✅ |
| 評測 CLI（`zhuin eval`）：句準確率、字準確率、每百字選字次數 | ✅ |
| 真實資料管線（教育部辭典／維基／維基新聞）與基線評測 | ✅ 見 [docs/BASELINE.md](docs/BASELINE.md)：bigram v0 為每百字選字 6.57 次；trigram＋KN 降到 4.67 次，加 jieba 斷詞 4.52 次，擴大到維基全量為 4.21 次（預設剪枝後 4.29 次，top1 句準確率 65.6%） |
| jieba 斷詞前處理（`tools/segment_corpus.py`） | ✅ |
| 維基全量語料（`tools/build_wiki_parts.sh`） | ✅ |
| 可 mmap 的緊湊模型格式（載入 50 秒 → 0.25 秒；預設 474 MB） | ✅ |
| Windows TSF 外殼（`shell/`）：組字、游標編輯、逐詞改字、分頁／選字鍵、中文標點、全形／半形 | ✅ CI 已編譯並在 Windows 上測試安裝；UI 行為待實機回報 |
| 語言列按鈕（中／英）、設定程式、自訂詞彙、輸入法圖示 | ✅ |
| MSI 安裝程式（WiX v4；x64＋x86＋模型，自動註冊） | ✅ CI 於 Windows 實際安裝／解除安裝驗證 |
| 華碩風格 Ctrl 標點、符號選單、Emoji 候選、依選字調整順序、中英混打自動判斷 | ✅ |
| 單檔 MSI 發佈到 GitHub Releases、開始功能表與設定程式的解除安裝入口 | ✅ |
| 其他鍵盤配置、模糊音、UWP 候選視窗、簽章、神經網路重排 | ⏳ |

## 使用

```bash
cargo build --release
# 訓練（範例資料，僅供冒煙測試）
target/release/zhuin train --lexicon data/sample/lexicon.tsv --corpus data/sample/corpus.txt --out model
# 評測；--order 1|2|3 選語言模型階數（預設 3），--no-tone 模擬省略聲調
target/release/zhuin eval --model model --test data/sample/test.tsv --verbose
# 轉換（大千鍵盤按鍵或直接給注音）
target/release/zhuin convert --model model --keys "su3cl3"
```

`data/sample/` 的測試句與訓練語料重疊，**只能驗證程式能跑，不代表真實準確率**。
真實評測請依 [docs/DATA.md](docs/DATA.md) 準備資料，並使用 held-out 測試集。

## 結構

- `crates/zhuin-core`：引擎函式庫（無外部相依）
- `crates/zhuin-cli`：`zhuin` 命令列工具
- `tools/`：資料前處理腳本（Python）
- `docs/DATA.md`：資料來源、授權與建置流程
