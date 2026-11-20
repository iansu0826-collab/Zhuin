# Zhuin 0.11.2 安裝檔

**單一檔案下載**：到本儲存庫的 Releases 頁面（v0.11.2）下載 `Zhuin-0.11.2.msi`，直接雙擊安裝。

以下是分割檔的下載方式（備用）。

GitHub 單檔上限 100 MB，所以 `Zhuin-0.11.2.msi` 切成 3 份。

1. 分別點開下列三個檔案，按右上角的 **下載（Download raw file）** 按鈕，存到同一個資料夾：
   - `Zhuin-0.11.2.msi.001`
   - `Zhuin-0.11.2.msi.002`
   - `Zhuin-0.11.2.msi.003`
2. 在該資料夾開 **命令提示字元（cmd）**，合併：

       copy /b Zhuin-0.11.2.msi.001+Zhuin-0.11.2.msi.002+Zhuin-0.11.2.msi.003 Zhuin-0.11.2.msi

3. （建議）在 PowerShell 確認完整，結果應為 `12CF401B349D1ED556A2B1399F66F0B85EC23163FEFCA0ABE86846646396BDA4`：

       Get-FileHash .\Zhuin-0.11.2.msi

4. 雙擊 `Zhuin-0.11.2.msi` 安裝（會自動升級舊版，不需要關閉其他程式）。

這個分支只放安裝檔，下載完可以在 GitHub 上刪除。

## 解除安裝
任選一種，自訂詞彙與學習紀錄（`%APPDATA%\Zhuin`）都會保留：
- 開始功能表 > Zhuin > **Uninstall Zhuin**
- Zhuin 設定程式左下角的 **解除安裝 Zhuin…** 按鈕
- 設定 > 應用程式 > 已安裝的應用程式 > Zhuin Bopomofo IME

不需要關閉其他程式；被程式佔用的輸入法檔案會在下次重新開機時自動刪除。
