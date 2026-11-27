"""Write the installer's scrollable texts (shell/installer/*.rtf) from the plain texts below.

Non-ASCII characters become RTF \\u escapes, so the files are ASCII and do not depend on the
MSI code page. Lines starting with "# " are headings; "- " starts a bullet.
Run: python3 tools/make_installer_rtf.py
"""
import os

WELCOME = """這個精靈會在電腦上安裝 Zhuin 注音輸入法（大千鍵盤，整句自動選字）。

# 安裝前
- 不需要關閉其他程式，也不需要重新開機。
- 已安裝舊版時會直接升級，設定、自訂詞彙與學習紀錄都會保留。
- 需要系統管理員權限，以及約 400 MB 的磁碟空間。
- 輸入法與設定程式都不會連線到網路。
- 本軟體著作權屬 Copyright (C) 2026 Zhuin Contributors，以 GNU GPL-3.0-only 授權釋出（不提供任何擔保；使用者得依 GPL-3.0 條款自由重製、修改與再散布，原始碼位於 https://github.com/iansu0826-collab/Zhuin）。完整授權條款與第三方元件／資料聲明安裝於程式目錄的 licenses 資料夾（LICENSE.txt、THIRD_PARTY_NOTICES.txt）。

# 安裝完成後
- 按 Windows 鍵＋空白鍵 切換到「注音 (Zhuin)」，單按 Shift 切換中文／英文。
- 第一次安裝完成會打開「快速上手」說明；之後在開始功能表的「Zhuin 設定」可以找到所有設定，按 F1 搜尋說明。
- 升級時，按「完成」後會列出還在使用舊版的程式：支援自動重新啟動的程式，可以選擇讓它們自動重開；其他程式關閉再開啟即可。檔案總管、工作列與開始功能表會在下次登入後使用新版。

按「下一步」繼續。"""

ERROR = """安裝沒有完成，所做的變更都已經還原；原本安裝的版本（如果有）仍可照常使用。

# 常見原因
- 沒有系統管理員權限：以系統管理員帳號重新執行安裝檔。
- 磁碟空間不足：系統磁碟需要約 400 MB 的可用空間。
- 安裝檔下載不完整：重新下載後再試一次；可以用 PowerShell 的 Get-FileHash 核對 Releases 頁面上的 SHA-256。
- 另一個程式正在安裝或更新：等它完成後再試。

# 仍然失敗時
在「命令提示字元」切換到安裝檔所在的資料夾，執行：
    msiexec /i Zhuin-版本.msi /l*v install.log
安裝過程會記錄在 install.log，檔案最後幾十行通常會寫出失敗的原因。

按「完成」結束。"""


def esc(text):
    out = []
    for c in text:
        o = ord(c)
        if c in "\\{}":
            out.append("\\" + c)
        elif o < 128:
            out.append(c)
        else:
            for unit in c.encode("utf-16-le").hex(" ", 2).split():  # UTF-16 code units
                u = int.from_bytes(bytes.fromhex(unit), "little")
                out.append("\\u%d?" % (u - 65536 if u > 32767 else u))
    return "".join(out)


def rtf(text):
    body = []
    for line in text.split("\n"):
        if line.startswith("# "):
            body.append("\\pard\\sb120\\b " + esc(line[2:]) + "\\b0\\par\\pard")
        elif line.startswith("- "):
            body.append("\\fi-180\\li180 \\u8226? " + esc(line[2:]) + "\\par\\pard")
        else:
            body.append(esc(line) + "\\par")
    return ("{\\rtf1\\ansi\\ansicpg950\\deff0{\\fonttbl{\\f0\\fnil\\fcharset136 Microsoft JhengHei UI;}}"
            "\\viewkind4\\uc1\\pard\\f0\\fs18\n" + "\n".join(body) + "\n}\n")


here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shell", "installer")
for name, text in (("welcome.rtf", WELCOME), ("error.rtf", ERROR)):
    with open(os.path.join(here, name), "w", encoding="ascii", newline="\r\n") as f:
        f.write(rtf(text))
    print("wrote", name)
