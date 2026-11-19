# Zhuin 0.3.6 安裝檔（分割下載）

GitHub 單檔上限 100 MB，所以 `Zhuin-0.3.6.msi` 切成 3 份。

1. 分別點開下列三個檔案，按右上角的 **下載（Download raw file）** 按鈕，存到同一個資料夾：
   - `Zhuin-0.3.6.msi.001`
   - `Zhuin-0.3.6.msi.002`
   - `Zhuin-0.3.6.msi.003`
2. 在該資料夾開 **命令提示字元（cmd）**，合併：

       copy /b Zhuin-0.3.6.msi.001+Zhuin-0.3.6.msi.002+Zhuin-0.3.6.msi.003 Zhuin-0.3.6.msi

3. （建議）在 PowerShell 確認完整，結果應為 `2BE16AD61D084F0146EC46C58A48C278DD3033530D7071DC0C5347A9DF3B3743`：

       Get-FileHash .\Zhuin-0.3.6.msi

4. 雙擊 `Zhuin-0.3.6.msi` 安裝（會自動升級舊版），完成後登出再登入。

這個分支只放安裝檔，下載完可以在 GitHub 上刪除。
