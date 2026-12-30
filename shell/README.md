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

## 功能與操作

使用者看得到的所有功能、按鍵與設定都寫在根目錄的 [README.md](../README.md)。這份文件只說明外殼的實作、建置、安裝程式與測試。

### 外殼的實作重點

- **按鍵**：`ITfKeyEventSink` 收按鍵（`OnTestKeyDown` 與 `OnKeyDown` 用同一個 `Decide` 判斷，不會不一致）；Ctrl＋Alt＋R 以 `ITfKeystrokeMgr::PreserveKey` 註冊（按鍵事件收不到 Alt 組合鍵）。
- **前文與重新轉換**：開始新的一段時以同步讀取的 edit session 取游標前最多 64 個字（`TextBeforeCaret`），讀不到時沿用先前送出的字；輸入法沒有用掉的 Enter（送出訊息、換行）會清除前文，曾讀到文字的輸入框變空時（用滑鼠按「傳送」）也視為沒有前文；重新轉換把選取範圍（或游標前的中文字）設為 selection，再在上面開始組字，所以 Enter 取代原文、Esc 放回原文。
- **欄位**：input scope 為密碼／PIN、或 `GUID_COMPARTMENT_KEYBOARD_DISABLED`、`GUID_COMPARTMENT_EMPTYCONTEXT` 時不組字；`IS_PRIVATE` 時照常打字但不學習。
- **引擎**：`EngineHost` 以 `LoadLibrary` 載入 `zhuin_ffi.dll`，每個程式共用一份引擎（模型、詞庫、學習），每個執行緒的文字服務各有一個輸入工作階段，所有呼叫以同一把鎖依序執行；文件取得焦點時在背景載入，之後保留到程式結束（學習紀錄每次送出就寫入檔案）。
- **候選視窗**：Direct2D／DirectWrite 自繪的彈出視窗；另實作 `ITfCandidateListUIElementBehavior`（UI-less）。
- **設定**：設定程式寫 `%APPDATA%\Zhuin\settings.ini`，文字服務在下一個按鍵時比對檔案時間後重新載入。
- **單按 Shift**：WPF、XAML（開始搜尋）等自行處理 TSF 按鍵的程式只轉送測試時吃下的按鍵，所以在 `OnTestKeyDown`／`OnTestKeyUp` 也判斷單按 Shift（只切換一次）。
- **開始搜尋（沉浸式模式）**：`TF_TMF_IMMERSIVEMODE` 時候選視窗建立時就以文件視窗（`ITfContextView::GetWnd` 的最上層視窗）為擁有者，否則會畫在搜尋面板後面；沙盒程式由 `GetUserProfileDirectoryW` 找到使用者資料夾，`settings.ini` 與 `user_words.tsv` 開放唯讀給 App 容器。
- **英數模式括號配對**：以 `InsertTextAtSelection` 插入一對並把游標移到中間；IMM32 程式（`TS_SS_TRANSITORY`）不配對。
- **診斷記錄**：在 `settings.ini` 的 `[Zhuin]` 加上 `Trace=1`，每個程式會把焦點、按鍵、候選視窗位置寫到自己暫存資料夾的 `zhuin-trace.log`（沙盒程式為 `%LOCALAPPDATA%\Packages\<套件>\AC\Temp`）。預設關閉。

## 建置與安裝

### 下載安裝檔（一般使用）
到 [Releases](https://github.com/iansu0826-collab/Zhuin/releases/latest) 下載 `Zhuin-<版本>.msi`（含完整模型）。
發佈流程（在自己的 Windows 上，從版本庫根目錄執行）：

1. 更新 `shell/src/zhuin.rc` 版本號與 `docs/RELEASE_NOTES.md`，提交並推送到 `main`。
2. 打包：`.\shell\installer\build-release.ps1 -Model <model資料夾> -Version <a.b.c> -Out build\Zhuin-<a.b.c>.msi`。`<model資料夾>` 要有 `model.bin` 和 `rerank\`（可用已安裝版本的 `C:\Program Files\Zhuin\<版本>\model`）；缺 `rerank\` 時安裝檔沒有神經網路選字。
3. 安裝這個 MSI 並實測。
4. 建立 Release：`gh release create v<a.b.c> build\Zhuin-<a.b.c>.msi --target main --title "Zhuin <a.b.c>" --notes-file <版本說明檔> --latest`
5. 簽署更新資訊：`tools\update\sign-update.ps1`（見下方「線上更新」）。

`msi-download` 分支保存 `model.bin` 的分檔，GitHub Actions `windows-shell` 用它量測記憶體與延遲。該分支的 `release-msi` 工作流程是舊的發佈方式（最後一次發佈 0.12.8），**現在不要用來發佈**：分檔不含 `rerank\`，做出的安裝檔沒有神經網路選字，也沒有更新簽章；而推送到該分支就會觸發它建立 Release。

### 取得建置成品（開發用）
GitHub Actions `windows-shell` 每次都會編譯 x64/x86、建置測試用 MSI，並**在 Windows 上實際安裝→在檔案使用中升級→驗證→解除安裝**，再另外安裝一次、設為預設輸入法，在記事本與 WPF 文字方塊用真實按鍵打字並讀回結果，並在 WPF 文字方塊測試重新轉換與取消（`installer/typing-test.ps1`）。成品為 `zhuin-windows`（含 `x64\`、`x86\`、`Zhuin-sample-model.msi`、安裝腳本）。

### 建置含真實模型的 MSI（在你的 Windows 上）
需要 .NET SDK（`winget install Microsoft.DotNet.SDK.8`）。WiX 工具與 UI 擴充（安裝畫面）會由腳本自動安裝。

```powershell
# Dist = 解壓後的 zhuin-windows 資料夾（內有 x64\、x86\）；Model = 內含 model.bin 的資料夾
Set-ExecutionPolicy -Scope Process Bypass -Force
.\installer\build-msi.ps1 -Dist C:\path\to\zhuin-windows -Model C:\path\to\model -Version 0.2.0 -Out Zhuin.msi
```

安裝（系統管理員）：雙擊 `Zhuin.msi`，或

```powershell
msiexec /i Zhuin.msi /qn /l*v install.log
```

雙擊時依序顯示：歡迎（安裝說明：不需關閉程式、升級保留資料、如何切換）→ 準備安裝 → 進度 → **安裝成功**（第一次安裝與升級各有說明，勾選「開啟快速上手說明」；第一次安裝時預設勾選）或**安裝失敗**（說明已還原變更與常見原因）。

MSI 會安裝到 `C:\Program Files\Zhuin\<版本>\`（x64、x86、model 三個子資料夾；每個版本各自一個資料夾），自動執行 `regsvr32` 註冊 64 與 32 位元版本，並在開始功能表建立「Zhuin 設定」與「解除安裝 Zhuin」。

升級：版本號必須變大（`-Version`）；同一個 UpgradeCode 會自動取代舊版。

安裝（含升級）完成後，會自動把「注音 (Zhuin)」加入安裝者的中文（臺灣）鍵盤清單；設定程式也有「加入鍵盤清單」與「設為預設輸入法」按鈕（後者等同「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」）。命令列：`zhuin_settings.exe /enable`、`/disable`、`/default`。

解除安裝（任選一種；第一步可選擇保留 `%APPDATA%\Zhuin` 個人化資料，或選擇不保留並將所有設定、快取、資料夾、排程與 `HKLM`／`HKCU` 註冊表規則全數永久刪除）：
- 開始功能表 > Zhuin > 「解除安裝 Zhuin」
- Zhuin 設定 >「關於」>「解除安裝 Zhuin…」
- 設定 > 應用程式 > 已安裝的應用程式 > Zhuin 注音輸入法
- 命令列：`msiexec /x Zhuin.msi`（`/qn` 靜默模式預設保留，加上 `ZHUIN_PURGE_DATA=1` 則全數永久刪除）

**升級不用關程式**：輸入法 DLL 與模型會被所有開著的程式載入，所以每個版本裝在自己的資料夾（`Program Files\Zhuin\<版本>`）：升級時不覆蓋使用中的檔案，不會出現「檔案使用中，請關閉程式」的提示，也不會要求重新開機。裝完後**新開的程式立即使用新版**。安裝畫面按「完成」時，`zhuin_settings.exe /after-install` 用 Windows 重新啟動管理員（Restart Manager）找出還在使用舊版的程式：有視窗、且向 Windows 註冊了自動重新啟動的一般程式（例如 Office、多數瀏覽器）預設勾選，正常關閉後自動重開（`RmShutdownOnlyRegistered`，不強制關閉，未存檔的文件程式會先詢問）；其他有視窗的程式可自行勾選，會像按 X 一樣關閉再開啟；沒有視窗的只列出名稱。**檔案總管（桌面、工作列、開始功能表）與 Windows 自己的元件一律不關閉**（0.12.0 會關閉檔案總管，部分電腦因此黑畫面到登出為止），下次登入後使用新版；萬一桌面消失，會自動重新啟動檔案總管。`/after-install ... /dry-run <檔案>` 只寫出判斷結果，CI 的升級測試用它確認不會動到檔案總管與安裝程式。舊版被佔用的檔案在下次重新開機時自動刪除。解除安裝（開始功能表或設定程式）也一樣不需要關閉程式。

### 線上更新（0.23.0 起）

`zhuin_update.exe` 是唯一會連網的程式；設定程式只啟動它，並讀它寫下的狀態。

- **更新資訊**：Release 的兩個附件 `zhuin-update.txt`（`version` 四段版本、`file`、`size`、`sha256`、`key`、`note`）與 `zhuin-update.sig`（ECDSA P-256 對整個文字檔的簽章）。公鑰編在 `src/update_keys.h`。沒有這兩個附件時視為沒有更新。
- **兩個工作排程**（`\Zhuin`，安裝與升級時登記，解除安裝時移除）：`Update check` 以登入的使用者執行，登入時與每 6 小時各一次，關閉或未到期就直接結束；`Update install` 以 SYSTEM 執行，沒有觸發條件，一般使用者只能啟動、不能修改。
- **靜默安裝**：SYSTEM 工作不讀任何使用者能寫的檔案；先檢查 `HKLM\Software\Zhuin\Update\AllowSilent`（管理員同意），再自行下載到 `Program Files\Zhuin\update`、驗證，並鎖住檔案直到 `msiexec /qn` 結束。同一版失敗三次就改為請使用者安裝。記錄在同一資料夾的 `install.log`。
- **設定**在 `%APPDATA%\Zhuin\update.ini`，不放進 `settings.ini`：升級後仍在執行的舊版觸控鍵盤會整份重寫 `settings.ini`，洗掉它不認得的鍵。

**金鑰（只做一次）**：

```powershell
.\tools\update\new-key.ps1 -Backup "$HOME\Documents\zhuin-update-key-1.pfx"
```

私鑰放進你的 Windows 憑證庫（不可匯出），並以你輸入的密碼加密備份；公鑰寫進 `update_keys.h`，要提交。備份請另存一份到別的地方：私鑰與備份都遺失時，已安裝的使用者只能手動更新。`update_keys.h` 沒有金鑰時 `build-release.ps1` 會停止。

**每次發佈後**（Release 已有 MSI），簽署你下載並測試過的那個 MSI；同版本重新上傳 MSI 後也要再做一次：

```powershell
.\tools\update\sign-update.ps1 -Msi .\Zhuin-0.23.0.msi -Note '第一項重點', '第二項重點'
```

它會核對 MSI 內外的版本、確認與 Release 上的檔案相同，再要求你輸入版本號才上傳。預設使用最舊的可用金鑰，因為已安裝的版本只認得當時編入的金鑰。

### 不用 MSI（開發用）
`scripts\install.ps1` / `uninstall.ps1`（以 regsvr32 直接註冊）。

## 目前限制（誠實清單）

- 候選視窗是自繪的彈出視窗；開始搜尋、Windows 設定與市集 App 已註冊支援（IMMERSIVESUPPORT），這些沙盒程式可讀取 `settings.ini` 與 `user_words.tsv`（設定可關閉），但不能寫入，所以學習紀錄與快捷文字不在那裡更新或使用。
- 候選清單是「游標處的詞」；游標在多字詞中間時以該詞為單位。
- 組字區只能用 Shift＋方向鍵選取（供加入自訂詞彙）；候選與符號可用滑鼠點選，但組字區本身不能用滑鼠移動游標。
- MSI 沒有簽章，SmartScreen／部分防毒可能警告；安裝畫面沒有安裝路徑選擇（GPL-3.0 授權與第三方聲明已附於歡迎頁、設定「關於」頁與安裝目錄 `licenses\`）。
- 重新轉換與「接著前文選字」需要程式讓輸入法讀取文字（完整支援 TSF 的程式：Word、多數瀏覽器、WPF／UWP 程式）。傳統 Win32 編輯框（例如舊版記事本）只把組字區交給 TSF，讀不到前後文：Ctrl＋Alt＋R 不會有反應，接著前文改用上一次送出的字。

- 英文後面只有 2 個按鍵的一聲字（例如 hello 後打 ㄕㄨ）不會自動拆開，以免把英文單字的結尾誤拆；在英文上按 ↓ 可選拆開的選項。
- 簡體輸出是逐字轉換（台灣→台湾、軟體→软体），不會換成大陸用詞（软件）。
- 32 位元程式若位址空間零碎（最大連續可用空間小於約 400 MB），無法載入模型，Zhuin 在該程式中會變成普通鍵盤；64 位元程式沒有這個問題。量測見 [docs/RESOURCES.md](../docs/RESOURCES.md)。
