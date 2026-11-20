# Zhuin（注音）

以「輸入準確性、最少選字次數」為目標的 Windows 注音輸入法。

架構：**Rust 引擎（跨平台、可量測）＋ 薄的 C++ TSF 殼**，兩者以 C ABI（`zhuin_ffi.dll`）連接。

## 下載安裝

到 [Releases](https://github.com/iansu0826-collab/Zhuin/releases/latest) 下載最新的 `Zhuin-<版本>.msi`（單一檔案，含模型），雙擊安裝即可，不需要關閉其他程式；新開的程式會立即使用新版（已開著的程式重開後生效）。
安裝時會自動把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單，用 Win+Space 切換；要設為預設輸入法，開「Zhuin 設定」>「一般」>「設為預設輸入法」。
功能與快速鍵見 [shell/README.md](shell/README.md)。

解除安裝：開始功能表 > Zhuin > Uninstall Zhuin、Zhuin 設定 >「關於」>「解除安裝 Zhuin…」，或 Windows 設定 > 應用程式；使用者資料 `%APPDATA%\Zhuin` 會保留。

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
| 真實資料管線（教育部辭典／維基／維基新聞）與基線評測 | ✅ 見 [docs/BASELINE.md](docs/BASELINE.md)：bigram v0 為每百字選字 6.57 次；trigram＋KN 降到 4.67 次，加 jieba 斷詞 4.52 次，擴大到維基全量為 4.21 次 |
| 口語語料（CC-100）、常用詞先驗、變調別名、輕聲字可用本調輸入 | ✅ 目前交付模型（v9）每百字選字：口語 3.15 次、維基 3.44 次（v4 為口語 6.22 次） |
| 新詞發掘（語料中 3,913 個詞庫沒有的詞：川普、霸凌、寶可夢、客製化…） | ✅ v7：含新詞的句子每百字選字 3.83 → 3.54，其他測試集持平 |
| 罕用字：Big5 全部漢字＋Unicode 繁體罕用字（共 24,133 個單字，例如「芶」），排在候選清單後面 | ✅ v8 |
| 依用法分配讀音（ㄍㄡ 不再出「區」、ㄍㄨ 不再出「家」）、台灣常用詞（台北、平台、幹嘛…）、台灣讀音 | ✅ v9：每百字選字 維基 3.80 → 3.44、口語 3.53 → 3.15 |
| jieba 斷詞前處理（`tools/segment_corpus.py`） | ✅ |
| 維基全量語料（`tools/build_wiki_parts.sh`） | ✅ |
| 可 mmap 的緊湊模型格式（載入 50 秒 → 0.25 秒；預設 474 MB） | ✅ |
| Windows TSF 外殼（`shell/`）：組字、游標編輯、逐詞改字、分頁／選字鍵、中文標點、全形／半形 | ✅ CI 在 Windows 上實際安裝測試，並經實機使用 |
| 語言列按鈕（中／英）、設定程式、自訂詞彙、輸入法圖示 | ✅ |
| MSI 安裝程式（WiX v4；x64＋x86＋模型，自動註冊） | ✅ CI 於 Windows 實際安裝／解除安裝驗證 |
| 華碩風格 Ctrl 標點、符號選單、Emoji 候選、依選字調整順序、中英混打自動判斷 | ✅ |
| 數字鍵自動判斷、大小寫混合英文（iPhone）、英文後直接接中文 | ✅ |
| 候選字視窗：Direct2D 繪製（彩色 Emoji、深色模式、Windows 11 風格、多螢幕 DPI）、直式／橫式、展開表格、分組、讀音、來源標記、放大字形、滾輪翻頁、右鍵選單 | ✅ |
| 聯想詞（送出後列出常接的詞，Shift＋選字鍵選取；預設關閉，在設定開啟） | ✅ |
| 設定程式：Windows 11 風格、即時套用、候選視窗預覽、自訂詞彙與學習紀錄管理、跟隨 Windows 文字大小、Mica 背景 | ✅ |
| 單檔 MSI 發佈到 GitHub Releases、自動加入鍵盤清單、設為預設輸入法、解除安裝入口 | ✅ |
| 密碼欄位保護、每個程式記住中英、快捷文字代碼、簡體輸出、括號自動配對、匯出／匯入、自動檢查更新、候選字 UI 元素（UI-less） | ✅ |
| 自訂詞與自訂字優先：打相同注音預設就是它、候選清單排第一（單打一個音時預設為自訂字） | ✅ |
| 學習紀錄只存「詞語組合＋次數」（不記錄打字順序、有數量上限），舊紀錄自動彙總 | ✅ |
| 升級不需關閉程式（每版一個資料夾，新開的程式立即使用新版） | ✅ CI 在檔案使用中的情況下實測升級 |
| 隨機輸入壓力測試、資源占用（記憶體、每鍵延遲、32 位元位址空間）與安全性（資料夾權限、安裝程式）自動檢查 | ✅ 見 [docs/RESOURCES.md](docs/RESOURCES.md) |
| 32 位元程式的模型載入（位址空間零碎時會失敗）、降低每個程式的私有記憶體 | ⏳ |
| 其他鍵盤配置、模糊音、簽章、神經網路重排 | ⏳ |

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

## 已知限制

- 32 位元程式若位址空間零碎（最大連續可用空間小於約 700 MB），無法載入 693 MB 的模型，Zhuin 在該程式中會變成普通鍵盤；64 位元程式不受影響。
- 每個使用過輸入法的程式約有 54–79 MB 的私有記憶體（詞庫索引），模型本身則由各程式共用。
- 其餘見 [shell/README.md](shell/README.md) 的「目前限制」與 [docs/RESOURCES.md](docs/RESOURCES.md)。

## 結構

- `crates/zhuin-core`：引擎函式庫（無外部相依）
- `crates/zhuin-cli`：`zhuin` 命令列工具
- `tools/`：資料前處理腳本（Python）
- `docs/DATA.md`：資料來源、授權與建置流程
