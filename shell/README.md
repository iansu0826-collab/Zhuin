# Windows 外殼（TSF 文字服務）

把 Rust 引擎接到 Windows 的 Text Services Framework。

```
應用程式 ──TSF──▶ zhuin_tip.dll（C++，COM 文字服務、語言列、候選視窗）
                       │  LoadLibrary + C ABI（shell/include/zhuin.h）
                       ▼
                 zhuin_ffi.dll（Rust）── 輸入工作階段（緩衝區、游標、逐詞改字、分頁、標點）
                       │ mmap
                       ▼
                 model\model.bin        使用者資料：%APPDATA%\Zhuin\
```

所有編輯邏輯都在 Rust 的 `Session`（可在 Linux 上單元測試），C++ 只做按鍵轉譯與畫面呈現。

## 操作（標準／大千鍵盤）

| 按鍵 | 行為 |
|---|---|
| 字母、數字、`, . / ; -` | 輸入注音；組字區顯示目前最佳整句（底線）。尚未完成的音節以注音顯示 |
| 空白 | 有未完成音節時＝一聲；否則開啟「游標處那個詞」的候選清單 |
| ↓ | 開啟候選清單；清單中 ↑↓ 移動反白 |
| 1–9（或自訂選字鍵） | 選擇候選；只替換游標處的詞，其餘不變 |
| PageUp／PageDown、←／→（清單中） | 換頁 |
| Enter | 清單中：選取反白項；否則送出整個組字 |
| Esc | 清單中：關閉清單；否則取消組字 |
| ←、→、Home、End | 在組字緩衝區內移動游標 |
| Backspace、Delete | 刪除（先刪正在輸入的音節按鍵，再刪已完成的音節） |
| Ctrl＋`,` `.` `'` `;` | 中文標點 ，。、；（與華碩智慧輸入法相同） |
| Ctrl＋`[` ／ Ctrl＋`]`（加 Shift 為『』） | 預設的「（」）先放進組字區，同時開啟**標點選單**：所有開（閉）括號「『《〈（【〔〖｛［“‘﹁﹃ 與其他中文標點。數字、↑↓＋Enter 或滑鼠選取可替換；Esc 或繼續打字＝保留預設 |
| Ctrl＋Shift＋`:` `?` `!` `{` `}` `(` `)` `_` | ：？！『』（）— |
| 重音鍵 `` ` `` | 開啟**標點與特殊符號選單**：Tab／PageUp／PageDown 換分類，↑↓ 移動、←→ 換頁，Enter 或數字鍵選取，Esc（或再按一次 `` ` ``）關閉 |
| Shift＋符號鍵、`=` `[` `]` `\` `'` | 全形模式：輸入全形符號（Shift+9＝（、Shift+/＝？）；半形模式：由應用程式輸入半形符號 |
| 單按 Shift | 切換中文／英文 |
| Shift＋空白 | 切換全形／半形（預設全形，可在設定改） |

**中英混打**（預設開啟，可在設定關閉）：中文模式下直接打英文單字即可。打中文時每個音節後面都會按聲調鍵或空白，所以「連續打、拆成兩個以上音節或不合法音節」的字母會自動變成英文（半形），例如 `hello`、`我想買iphone`。英文單字後按空白會輸出「單字＋空格」；單字中的數字與符號照原樣輸入；組字中按 Shift＋字母會開始一個大寫開頭的英文字；大寫字母前面還沒按聲調的鍵會併入同一個單字，所以 `iPhone`、`eBay`、`macOS` 會完整保留。英文單字後面直接打中文時，按下聲調鍵（ˇ ˋ ˊ ˙）會把前面能拼成一個字的鍵切回中文，例如 `release對吧`、`iPhone二手`；只有一個字母鍵的字（mp3、gpt4 這類）維持英文，一聲字（用空白鍵）目前需先按空白結束英文單字。

**候選字視窗的滑鼠操作**：點選候選字直接選用；滾輪或點下方的 ‹ › 翻頁；在候選字上按右鍵會列出「選用／加入自訂詞彙（固定優先）／清除學習紀錄／複製」（Esc 返回）。加入的詞會寫進 `%APPDATA%\Zhuin\user_words.tsv`，可再編輯；清除學習紀錄會清掉該詞的選字次數與「上次選的單字」，但整句的接續學習（`user.tsv`）不受影響。

**數字**：大千注音的數字列也是注音鍵（1 ㄅ、2 ㄉ、5 ㄓ、8 ㄚ、9 ㄞ、0 ㄢ；3 4 6 7 是聲調），所以用以下規則判斷：
- 沒有注音時直接按 3、4、6 → 數字。
- 拼不成一個音節的連續數字（2025、100、1994、3.14）→ 數字（半形），後面直接打中文時按聲調鍵會切回中文（2025年、100元）。
- 注音數字鍵後面按 Enter、標點，或按空白但拼不成字（1、2）→ 數字；數字後按空白不會多一個空格。
- 能拼成字的（0＋空白＝安、94＝愛、1j4＝不）仍是中文；在該字上按 ↓，候選清單第二個就是數字。Backspace 刪到剩一個合法音節時會變回注音。在英文單字上按 ↓ 可改用注音解讀。so、go、no、up、i 等本身也是合法注音的短英文字不會自動判斷，按 ↓ 時會出現在候選清單中。實測：最常用 5,000 個英文單字 99.5% 會被正確判斷；中文測試集 28,160 個音節沒有一個被誤判。

**全形／半形**：中文模式與英數模式**各自獨立**，Shift＋空白（或工作列右鍵選單）只切換目前所在模式。中文模式預設全形：Ctrl 標點、符號鍵、符號選單、標點選單都是全形，半形時改為一般半形（，→, 「」→"" （）→()）；中文模式的空白不受影響。英數模式預設半形，全形時所有可列印字元都變全形。兩者的預設值可在設定中改。

符號選單分類：常用標點、括號、數學、單位貨幣、箭頭、圖形、序號、希臘字母；另有「快捷文字」分類（見下）。選單內的符號會插入組字區游標處（若組字區是空的就直接送出）。

**工作列輸入指示器**：工作列右下角語言圖示旁會顯示「中」或「英」。
- 左鍵：切換中文／英文輸入。
- 右鍵：選單（中文輸入／英文輸入、中文標點、全形、編輯自訂詞彙；「設定…」開啟 Zhuin 設定程式）。

**滑鼠**：候選字清單與符號選單都可以直接用滑鼠點選（游標移上去會反白）。

## 設定與自訂詞彙

- 設定程式：開始功能表「Zhuin 設定」，或語言列選單 > 設定。可調選字鍵（`123456789`／`1234567890`／`asdfghjkl`）、每頁字數、候選字型大小、是否中文標點、輸入標點時是否一併送出、預設中／英。設定存於 `%APPDATA%\Zhuin\settings.ini`，切換視窗時生效。
- 快捷文字：`%APPDATA%\\Zhuin\\quick_text.tsv`，每行一個項目（`代碼<Tab>內容` 或只寫內容，如 `【】`），顯示為符號選單最後一個分類「快捷文字」。**注意：目前不支援華碩那種「輸入代碼自動帶出」，只能從選單挑選；修改後需重新啟動程式才會載入。**
- 自訂詞彙：`%APPDATA%\Zhuin\user_words.tsv`，每行 `詞<Tab>注音(可省略)<Tab>權重(可省略，預設 20000)`；省略注音時依每個字最常見的讀音自動推出（多音字請明寫注音）。儲存後切換視窗即生效。
- 使用者學習：送出的句子附加寫入 `%APPDATA%\Zhuin\user.tsv`（前後文），從候選清單選過的字詞寫入 `picks.tsv`；選過的會在候選清單往前排。設定「根據選字自動調整候選順序」可關閉：關閉時不記錄、也不套用已學到的資料（檔案保留，重新開啟就恢復）。自訂詞彙不受影響。
- 單字預設：從候選清單選了某個字並送出後，下次**單獨打那個音**時預設就是那個字（按 Enter 直接輸出），記錄在 `last_choice.tsv`。隨「根據選字自動調整候選順序」一起開關；emoji 不會成為預設。選字後繼續打字，已選的字會保留（只有被刪除或被插入切開的選字才取消）。
- Emoji：候選清單第一頁、文字候選下方會出現與游標處詞語（或同一句其他詞）相關的 emoji，例如「哈」→ 😂🤣😆、「謝謝」→ 🙏；選了會取代該詞。資料來自 Unicode CLDR 繁體中文關鍵字（Unicode License v3）加上手動補的口語詞。可在設定中關閉。候選視窗以 GDI 繪製，emoji 會顯示為單色。

## 建置與安裝

### 下載安裝檔（一般使用）
到 [Releases](https://github.com/iansu0826-collab/Zhuin/releases/latest) 下載 `Zhuin-<版本>.msi`（含完整模型）。
發佈流程：本機用 `build-msi-linux.sh` 建好 MSI → 切成 ≤90 MB 分檔推到 `msi-download` 分支（附 `VERSION`、`SOURCE_COMMIT`、`RELEASE_NOTES.md`）→ 該分支的 `release-msi` 工作流程會合併、核對 SHA256，並發佈為 `v<版本>` Release。

### 取得建置成品（開發用）
GitHub Actions `windows-shell` 每次都會編譯 x64/x86、建置測試用 MSI，並**在 Windows 上實際安裝→驗證→解除安裝**，成品為 `zhuin-windows`（含 `x64\`、`x86\`、`Zhuin-sample-model.msi`、安裝腳本）。

### 建置含真實模型的 MSI（在你的 Windows 上）
需要 .NET SDK（`winget install Microsoft.DotNet.SDK.8`）。WiX 工具會由腳本自動安裝。

```powershell
# Dist = 解壓後的 zhuin-windows 資料夾（內有 x64\、x86\）；Model = 內含 model.bin 的資料夾
Set-ExecutionPolicy -Scope Process Bypass -Force
.\installer\build-msi.ps1 -Dist C:\path\to\zhuin-windows -Model C:\path\to\model -Version 0.2.0 -Out Zhuin.msi
```

安裝（系統管理員）：雙擊 `Zhuin.msi`，或

```powershell
msiexec /i Zhuin.msi /qn /l*v install.log
```

MSI 會安裝到 `C:\Program Files\Zhuin\`（x64、x86、model 三個子資料夾），自動執行 `regsvr32` 註冊 64 與 32 位元版本，並在開始功能表建立「Zhuin 設定」。
安裝後到「設定 > 時間與語言 > 語言與地區 > 中文（臺灣）> 鍵盤選項 > 新增鍵盤」加入「注音 (Zhuin)」，用 Win+Space 切換。

升級：版本號必須變大（`-Version`）；同一個 UpgradeCode 會自動取代舊版。

安裝（含升級）完成後，會自動把「注音 (Zhuin)」加入安裝者的中文（臺灣）鍵盤清單；設定程式也有「加入鍵盤清單」與「設為預設輸入法」按鈕（後者等同「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」）。命令列：`zhuin_settings.exe /enable`、`/disable`、`/default`。

解除安裝（任選一種，使用者資料 `%APPDATA%\Zhuin` 都會保留）：
- 開始功能表 > Zhuin > 「解除安裝 Zhuin」（wixl 版名稱為 Uninstall Zhuin）
- Zhuin 設定程式左下角的「解除安裝 Zhuin…」按鈕（會先確認）
- 設定 > 應用程式 > 已安裝的應用程式 > Zhuin Bopomofo IME
- 命令列：`msiexec /x Zhuin.msi`

**重要**：輸入法 DLL 會被許多正在執行的程式載入。為了不強制關閉你的程式，升級／移除時被佔用的檔案會在**下次重新啟動**才替換，所以升級後請登出再登入（或重開機）。

### 在 Linux 上建 MSI（wixl）
CI 會把 Windows 編譯好的 DLL 推到 `windows-build` 分支；在 Linux 上可直接用它與模型建出 MSI：

```bash
sudo apt install wixl msitools
git fetch origin windows-build && git worktree add /tmp/winbuild FETCH_HEAD
shell/installer/build-msi-linux.sh /tmp/winbuild /path/to/model 0.3.2 Zhuin-0.3.2.msi
```

`Zhuin-wixl.wxs` 與 `Zhuin.wxs`（WiX v4）的升級代碼與安裝位置相同，可以互相升級。CI 的 `wixl-smoke` 會在 Windows 上實際安裝／測試／解除安裝 wixl 版 MSI。
限制：wixl 版的產品名稱與捷徑名稱是英文（Zhuin Bopomofo IME、Zhuin Settings、Uninstall Zhuin），因為 wixl 遇到中文名稱會當掉，而 Windows Installer 不接受 UTF-8 字碼頁。

### 不用 MSI（開發用）
`scripts\install.ps1` / `uninstall.ps1`（以 regsvr32 直接註冊）。

## 目前限制（誠實清單）

- **組字區游標、底線、候選視窗位置等 UI 行為尚未在真實桌面應用程式中實測**：CI 已驗證編譯、安裝、註冊與引擎（Windows 上打 `su3cl3` 得到「你好」），但按鍵與組字的實際表現需要實機回報。
- 候選視窗是自繪的彈出視窗；**UWP／商店應用程式與部分沙盒程式看不到它**（需實作 `ITfCandidateListUIElement`）。
- 候選清單是「游標處的詞」；游標在多字詞中間時以該詞為單位。
- 組字區內沒有選取範圍；候選與符號可用滑鼠點選，但組字區本身不能用滑鼠移動游標。
- MSI 沒有簽章，SmartScreen／部分防毒可能警告；MSI 介面是 Windows 內建的簡單進度畫面（無授權條款／路徑選擇畫面）。
- 語言列按鈕在 Windows 11 的工作列「輸入指示器」中是否顯示 中／英 取決於系統；選單與圖示在傳統語言列／系統匣中可用。
