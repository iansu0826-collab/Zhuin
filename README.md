# Zhuin 0.5.0 安裝檔

**單一檔案下載**：到本儲存庫的 Releases 頁面（v0.5.0）下載 `Zhuin-0.5.0.msi`，直接雙擊安裝。

以下是分割檔的下載方式（備用）。

GitHub 單檔上限 100 MB，所以 `Zhuin-0.5.0.msi` 切成 3 份。

1. 分別點開下列三個檔案，按右上角的 **下載（Download raw file）** 按鈕，存到同一個資料夾：
   - `Zhuin-0.5.0.msi.001`
   - `Zhuin-0.5.0.msi.002`
   - `Zhuin-0.5.0.msi.003`
2. 在該資料夾開 **命令提示字元（cmd）**，合併：

       copy /b Zhuin-0.5.0.msi.001+Zhuin-0.5.0.msi.002+Zhuin-0.5.0.msi.003 Zhuin-0.5.0.msi

3. （建議）在 PowerShell 確認完整，結果應為 `DC0397726918241B517A58CAF4D85542A2A7428A6286E1FF873B9A2D6123DE33`：

       Get-FileHash .\Zhuin-0.5.0.msi

4. 雙擊 `Zhuin-0.5.0.msi` 安裝（會自動升級舊版），完成後登出再登入。

這個分支只放安裝檔，下載完可以在 GitHub 上刪除。

## 解除安裝
任選一種，自訂詞彙與學習紀錄（`%APPDATA%\Zhuin`）都會保留：
- 開始功能表 > Zhuin > **Uninstall Zhuin**
- Zhuin 設定程式左下角的 **解除安裝 Zhuin…** 按鈕
- 設定 > 應用程式 > 已安裝的應用程式 > Zhuin Bopomofo IME

移除後請登出再登入（或重開機），被程式佔用的輸入法檔案才會刪除。
