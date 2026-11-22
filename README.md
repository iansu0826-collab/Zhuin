# Zhuin 0.12.3 發佈用分支

安裝檔請到本儲存庫的 Releases 頁面（v0.12.3）下載 `Zhuin-0.12.3.msi`，雙擊後依畫面說明安裝。

這個分支放的是語言模型 `model.bin`（GitHub 單檔上限 100 MB，所以切成 5 份）與發佈資訊：
推送到這個分支時，`release-msi` 工作流程會在 Windows 上合併並核對模型（`MODEL_SHA256`）、
從 `SOURCE_COMMIT` 編譯輸入法、建置 MSI、實際安裝測試，再發佈到 Releases（附 MSI 的 SHA-256）。

## 解除安裝
任選一種，自訂詞彙與學習紀錄（`%APPDATA%\Zhuin`）都會保留：
- 開始功能表 > Zhuin > **解除安裝 Zhuin**
- Zhuin 設定程式「關於」頁的 **解除安裝 Zhuin…** 按鈕
- 設定 > 應用程式 > 已安裝的應用程式 > Zhuin 注音輸入法

不需要關閉其他程式；被程式佔用的輸入法檔案會在下次重新開機時自動刪除。
