# zhuin-usage-band

在 Claude Code 輸入框上方顯示用量列:5 小時限制 %、重置倒數、本對話花費,每 5 秒更新。點「隱藏」收起,`/usage-bar` 切換。

放在 `.claude/skills/usage-band/`,Claude Code 開這個專案時(包括雲端對話)會自動載入。
如果這台電腦已經透過 `CLAUDE_CODE_PLUGIN_DIRS` 全域載入了 usage-band,這份會自動停用,避免出現兩條。
