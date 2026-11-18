# Windows 外殼（TSF 文字服務）

把 Rust 引擎接到 Windows 的 Text Services Framework。

```
應用程式 ──TSF──▶ zhuin_tip.dll（C++，COM 文字服務）
                       │  LoadLibrary + C ABI（shell/include/zhuin.h）
                       ▼
                 zhuin_ffi.dll（Rust，crates/zhuin-ffi）──mmap──▶ model\model.bin
```

- `zhuin_tip.dll`：註冊為「中文（臺灣）」的鍵盤輸入法，處理按鍵、組字（底線）、候選字視窗、送字。
- `zhuin_ffi.dll`：引擎。第一次按鍵時才載入（約 0.25 秒），模型以 mmap 對映，多個程序共用同一份頁面快取。
- 使用者學習：選字後附加寫入 `%APPDATA%\Zhuin\user.tsv`，下次啟動載入。

## 操作（標準／大千鍵盤）

| 按鍵 | 行為 |
|---|---|
| 字母、數字、`, . / ; -` | 輸入注音，組字區顯示目前最佳整句 |
| 空白 | 有未完成音節時＝一聲；否則開啟候選字清單 |
| ↓ | 開啟候選字清單（再按 ↓／↑／空白移動） |
| 1–9 | 選擇候選句；`Enter` 送出目前選取（未開清單時送出第一候選） |
| Esc | 取消組字（清單開啟時先關閉清單） |
| Backspace | 刪除一個按鍵 |
| 單按 Shift | 切換中文／英文 |
| Shift＋按鍵 | 送出組字後，按鍵照常輸入（英文標點、大寫字母） |

## 建置

需要 Windows、Visual Studio（C++ 桌面開發）、Rust、CMake。

```powershell
cargo build --release -p zhuin-ffi
cmake -S shell -B build/x64 -A x64
cmake --build build/x64 --config Release
# 32 位元程式也要能用：另外建 x86（cargo --target i686-pc-windows-msvc；cmake -A Win32）
```

GitHub Actions（`.github/workflows/windows-shell.yml`）會建置 x64 與 x86 並上傳 `zhuin-windows` 成品。

## 安裝（系統管理員 PowerShell）

```powershell
# 先訓練模型（見 docs/DATA.md），得到 model\model.bin
.\install.ps1 -Package .\dist -Model C:\path\to\model
# 然後：設定 > 時間與語言 > 語言與地區 > 中文（臺灣）> 鍵盤選項 > 新增鍵盤 > 「注音 (Zhuin)」
# 用 Win+Space 切換
.\uninstall.ps1
```

## 目前限制（誠實清單）

- **這個外殼尚未在真實 Windows 桌面上實測過**：已在 CI 以 MSVC 編譯，但按鍵、組字、候選視窗的實際行為需要你回報。
- 候選字視窗是自繪的彈出視窗；**UWP／商店應用程式與部分沙盒程式看不到它**，需之後實作 `ITfCandidateListUIElement`。
- 目前只有「整句候選」，尚未支援游標移到某個詞、再單獨換字。
- 沒有語言列按鈕、設定介面、圖示；中英切換靠 Shift。
- 沒有簽章；SmartScreen／部分防毒可能警告。
- 輸入法 DLL 會被載入每個使用它的程序，每個程序各自 mmap 模型（共用頁面快取）並各自保存使用者學習的記憶體疊加層（檔案為附加寫入，其他程序下次啟動才讀到）。
- 還沒有安裝程式（MSI），只有 PowerShell 腳本。
