#include "help.h"

#include <algorithm>
#include <cwctype>

namespace {
const wchar_t kBasic[] = L"基本輸入";
const wchar_t kWindow[] = L"候選字視窗";
const wchar_t kSymbols[] = L"標點與符號";
const wchar_t kSpecial[] = L"特殊輸入";
const wchar_t kWords[] = L"詞彙與學習";
const wchar_t kSystem[] = L"安裝與系統";

const std::vector<HelpTopic> kTopics = {
    // ---- basic typing
    {kBasic, L"打注音、整句自動選字",
     L"注音 打字 輸入 大千 鍵盤 聲調 一聲 空白 整句 選字 自動 轉換 組字 typing input tone bopomofo zhuyin",
     L"用大千鍵盤打注音，每個字打完按聲調鍵（3 ˇ、4 ˋ、6 ˊ、7 ˙），一聲按空白。\n"
     L"打字時組字區會自動顯示整句最可能的結果（有底線），不需要每個字都選；打完按 Enter 送出。"},
    {kBasic, L"修改選錯的字",
     L"改字 換字 錯字 選錯 候選 候選字 清單 下 方向鍵 選字 candidate fix",
     L"用 ← → 把游標移到選錯的字，按 ↓ 打開候選清單，用數字鍵或滑鼠選取。\n"
     L"只會替換游標所在的那個詞，其他字不變；選過的字詞會被記住，下次排在前面。"},
    {kBasic, L"修改已送出的字（重新轉換）",
     L"重新轉換 已送出 送出後 改字 反選 選取 Ctrl+Alt+R reconvert 回到組字區",
     L"送出後才發現錯字：選取那段文字（最多 32 個字）按 Ctrl＋Alt＋R，文字會回到組字區並打開第一個詞的候選清單，"
     L"像剛打完一樣用 ← → ↓ 修改，Enter 送出取代原文。沒有選取時，改游標前面那一串中文字（最多 8 個字）。"
     L"按 Esc 取消時，文字維持原樣。需要程式讓輸入法讀取文字（Word、多數瀏覽器、新式的 Windows 程式）；"
     L"傳統的編輯框（例如舊版記事本）讀不到，按了不會有反應。"},
    {kBasic, L"接著前文選字",
     L"前文 上下文 游標 接續 context 前面的字",
     L"開始打新的一段時，Zhuin 會讀取游標前面的幾個字當作上下文，例如前面是「很」，ㄕㄨㄞˋ 會選「帥」；前面是「電」，ㄋㄠˇ 會選「腦」（和前面的字合成一個詞）。"
     L"只在打字的當下讀取，不會儲存；密碼欄位不讀取。讀不到文字的程式（例如舊版記事本）改用上一次送出的字當上下文。按 Enter 送出訊息或換行後，會重新開始，不會把上一則訊息當成前文。"},
    {kBasic, L"模糊音",
     L"模糊音 分不清 ㄣㄥ ㄓㄗ ㄔㄘ ㄕㄙ 捲舌 前後鼻音 fuzzy",
     L"設定「智慧輸入」可以分別開啟 ㄣ／ㄥ、ㄓ／ㄗ、ㄔ／ㄘ、ㄕ／ㄙ 模糊音（預設關閉）：打其中一個音也找得到另一個音的字詞，"
     L"例如開啟 ㄣ／ㄥ 後打 ㄒㄧㄥ ㄨㄣˊ 也能選到「新聞」。讀音完全相符的字詞仍然排在前面。"},
    {kBasic, L"打錯字（相鄰按鍵、順序打反）",
     L"打錯 錯字 按錯 相鄰 旁邊的鍵 隔壁 順序 打反 太快 容錯 typo",
     L"按到旁邊同一類的鍵（聲母按成聲母、韻母按成韻母）也找得到字詞：例如 ㄋㄧˇ ㄏㄠˇ 打成 ㄎㄧˇ ㄏㄠˇ（d 在 s 旁邊）也能打出「你好」。"
     L"每個詞最多改一個鍵；打對的字詞仍排在前面，打出來本身就是字的讀音（例如 ㄌㄧˇ）只有整句明顯更通順時才會改。"
     L"可在設定「智慧輸入」>「按到相鄰的鍵」關閉。\n"
     L"同一個字的注音打太快、順序打反（ㄧㄋˇ），按下聲調鍵時會自動排回 ㄋㄧˇ；一聲（空白）不排序，因為空白也是英文單字的結尾。"},
    {kBasic, L"送出、取消與刪除",
     L"Enter Esc Backspace Delete Home End 送出 取消 刪除 退格 清除 游標 移動 commit cancel",
     L"Enter 送出整個組字區；Esc 取消。\n"
     L"Backspace 先刪正在打的注音按鍵，再刪前一個字（英文與數字逐字刪除）；Delete 刪游標後的字；← → Home End 在組字區內移動游標。"},
    {kBasic, L"切換中文／英文",
     L"Shift 中英 中文 英文 英數 模式 切換 工作列 switch english",
     L"單按 Shift 切換中文／英文輸入；也可以點工作列右下角的「中／英」。"},
    {kBasic, L"全形與半形",
     L"全形 半形 全型 半型 Shift+空白 寬度 標點 fullwidth halfwidth",
     L"Shift＋空白切換目前模式的全形／半形。中文與英數模式各自記住設定（預設皆為半形），可在設定「一般」改預設值。\n"
     L"組字中按空白或符號鍵（含 Shift＋符號）會放進組字區，仍可回頭選字（設定「輸入標點時一併送出」開啟時，符號會連同文字一起送出）。\n"
     L"中文半形模式下，空白鍵、直接按的符號鍵與 ` 符號選單皆為半形，但 Ctrl 快速標點與括號清單仍維持全形中文標點"
     L"（可在設定「標點與全形」>「中文半形模式維持全形標點」關閉，改回舊版全部跟隨半形的行為）。\n"
     L"切換到中文全形模式時，空白鍵、符號鍵、符號選單、Shift＋字母、中英混打與數字都會變成全形。"},
    {kBasic, L"罕用字與異體字",
     L"罕用字 難字 冷僻字 異體字 找不到 打不出來 沒有這個字 缺字 Big5 unicode 芶 rare character",
     L"Big5 的全部漢字，以及 Unicode 中其他繁體罕用字（共約 3.9 萬個單字，含擴充 B 區以後的 1.4 萬字）都可以打：打出讀音後按 ↓，罕用字排在候選清單的後面幾頁"
     L"（例如 ㄍㄡˇ 第 2 頁有「芶」）。擴充 B 區以後的字需要支援的字型（Windows 內建的新細明體-ExtB）才能正確顯示。這些字不會被整句自動選字選上，所以不影響一般打字；選過一次後會記住。"},
    {kBasic, L"選字鍵與每頁候選字數",
     L"選字鍵 asdf asdfghjkl 1234567890 每頁 數量 幾個 候選 select keys",
     L"設定「一般」可以改選字鍵（123456789、1234567890 或 asdfghjkl）與每頁顯示幾個候選字。"},

    // ---- candidate window
    {kWindow, L"翻頁",
     L"翻頁 下一頁 上一頁 滾輪 PageDown PageUp 箭頭 頁碼 scroll page",
     L"候選清單中按 PageUp／PageDown、← → 翻頁；按空白會關閉清單並輸入空白；也可以把滑鼠停在清單上滾動滾輪，或點底部的 ‹ ›。"},
    {kWindow, L"展開成表格",
     L"Tab 表格 展開 更多 同音字 一次 看更多 grid expand",
     L"清單開著時按 Tab（或點頁碼旁的小箭頭）展開成 6 欄表格，一次看更多候選字。\n"
     L"方向鍵移動，數字鍵選目前那一列，Tab 或 Esc 收回。"},
    {kWindow, L"候選字右鍵選單",
     L"右鍵 滑鼠右鍵 複製 加入自訂詞 固定 清除學習 選單 right click copy",
     L"在候選字上按滑鼠右鍵：選用、加入自訂詞彙（固定優先；已是自訂詞時為「從自訂詞彙刪除」）、清除學習紀錄（只清這個詞）、複製。按 Esc 回到清單。"},
    {kWindow, L"排列方式、深色模式與字型大小",
     L"橫式 直式 排列 深色 淺色 暗色 主題 外觀 字型 字級 字太小 字太大 密度 緊湊 寬鬆 行高 dark light theme font density",
     L"設定「候選字視窗」可以改排列方式（直式／橫式）、外觀（跟隨 Windows／淺色／深色）、字型大小與密度（標準／緊湊／寬鬆），"
     L"頁面上方有即時預覽。"},
    {kWindow, L"配色、輔色、半透明與動畫",
     L"配色 顏色 輔色 強調色 紙本 深海 高彩度 半透明 毛玻璃 壓克力 Acrylic 透明 不透明度 動畫 滑入 color accent animation",
     L"設定「候選字視窗」>「顏色與材質」：配色可跟隨外觀或選紙本、深海、高彩度；輔色（反白、讀音標籤、頁碼圓點）可跟隨 Windows 或自選；"
     L"輔色是一排色票，最後的 ＋ 打開 Windows 的調色盤自訂任何顏色，「輔色濃淡」滑桿把它調深或調淺；"
     L"「半透明材質」在 Windows 11 使用壓克力背景，「背景不透明度」調整濃淡；「動畫」控制清單滑入、翻頁滑動與反白移動，"
     L"Windows 關閉動畫效果時也不播放。高對比模式一律使用系統配色。"},
    {kWindow, L"設定視窗的配色與滑桿",
     L"設定視窗 配色 輔色 主題 顏色 紙本 深海 高彩度 滑桿 拖曳 字型大小 不透明度 每頁 slider theme",
     L"設定「一般」>「設定視窗」可以讓這個設定視窗和候選字視窗用同一組配色與輔色，或另外選（跟隨 Windows、紙本、深海、高彩度；"
     L"輔色可選藍、青、綠、橙、紅、紫）。字型大小、背景不透明度與每頁候選字數是滑桿：拖曳或點長條調整，"
     L"也可以用 Tab 移到滑桿再按 ← →。換頁與開關有動畫（「候選字視窗」>「動畫」可關閉）。"},
    {kWindow, L"候選字與讀音的字型",
     L"字型 字體 楷體 標楷體 明體 細明體 正黑體 注音 讀音 font",
     L"設定「候選字視窗」>「字型」可以分別選候選字與讀音標籤的字型：微軟正黑體、新細明體或標楷體。注音用楷體比較好認。"},
    {kWindow, L"讀音、分隔線、標記與放大",
     L"讀音 分隔線 分組 標記 自訂 圓點 放大 放大鏡 hover zoom",
     L"清單上方以標籤顯示正在改的詞的讀音；詞、單字、Emoji、英文之間有分隔線與間距；自訂詞標「自訂」，選過的詞有圓點；"
     L"頁碼列以圓點表示第幾頁，點圓點直接跳頁；滑鼠停在候選字上時，旁邊會放大顯示。每一項都可以在設定「候選字視窗」關閉。"
     L"打字時用 ← → 把游標移到某個詞，或打開它的候選清單，組字區會在那個詞下面畫粗的輔色底線。"},

    // ---- punctuation and symbols
    {kSymbols, L"Ctrl 快速標點",
     L"Ctrl 標點 逗號 句號 頓號 分號 冒號 問號 驚嘆號 刪節號 破折號 華碩 punctuation comma period",
     L"Ctrl＋,＝，　Ctrl＋.＝。　Ctrl＋'＝、　Ctrl＋;＝；\n"
     L"Ctrl＋Shift＋:＝：　Ctrl＋Shift＋?＝？　Ctrl＋Shift＋!＝！　Ctrl＋Shift＋( )＝（）　Ctrl＋Shift＋_＝—\n"
     L"與華碩智慧輸入法相同；可在設定「標點與全形」關閉。"},
    {kSymbols, L"括號與標點清單",
     L"括號 引號 書名號 Ctrl+[ Ctrl+] 「」 『』 《》 〈〉 （） 【】 bracket quote",
     L"Ctrl＋[ 先放入「，同時列出所有開括號與中文標點可以替換；Ctrl＋] 是閉括號」；加 Shift 為『』。\n"
     L"用數字鍵、↑↓＋Enter 或滑鼠選取；按 Esc 或繼續打字就保留預設的括號。"},
    {kSymbols, L"符號選單（` 鍵）",
     L"` 重音 波浪 符號 特殊符號 選單 數學 箭頭 圖形 序號 單位 貨幣 symbol menu",
     L"按數字 1 左邊的 ` 鍵，先列出分類：常用標點、括號、數學、工程符號、希臘字母、上下標與分數、單位貨幣、"
     L"箭頭、圖形、序號、注音符號、快捷文字。\n"
     L"選分類後符號以表格顯示：方向鍵、數字鍵或滑鼠選取，Tab 換分類，Backspace 回到分類，再按一次 ` 關閉。"},
    {kSymbols, L"希臘字母與工程符號",
     L"希臘 字母 alpha beta gamma pi sigma omega greek α β γ π σ Ω 歐姆 微 µ 角度 積分 偏微分 微分 無限大 "
     L"約等於 不等於 小於等於 工程 數學 物理 電學 上標 下標 平方 分數 math engineering",
     L"` → 希臘字母：大小寫共 48 個（α β γ … Ω）。\n"
     L"` → 工程符號：Ω ℧ µ ° ∠ ⊥ ∆ ∇ ∂ ∫ ∮ ∑ √ ∞ ≈ ≠ ≤ ≥ ± × ÷ ∈ ⊂ ∪ ∩ ∀ ∃ ℏ ℝ 等。\n"
     L"` → 上下標與分數：⁰ ¹ ² ³ ₀ ₁ ₂ ½ ¼ ¾ 等。"},
    {kSymbols, L"直接輸入注音符號與聲調",
     L"注音符號 ㄅㄆㄇ ㄏㄏ 聲調 調號 ˇ ˋ ˊ ˙ 符號 ↑ 上 方向鍵 不轉換 raw",
     L"組字中按 ↑：不轉換，直接送出打的注音（含聲調），例如 su3cl3 ＋ ↑ ＝ ㄋㄧˇㄏㄠˇ、s ＋ ↑ ＝ ㄋ、cc ＋ ↑ ＝ ㄏㄏ。\n"
     L"單獨的注音符號或聲調（ˉ ˊ ˇ ˋ ˙）：` → 注音符號。"},
    {kSymbols, L"快捷文字與代碼",
     L"快捷文字 常用語 片語 代碼 縮寫 地址 簽名 email 自訂符號 quick text phrase abbreviation code",
     L"設定「詞彙與學習」→ 快捷文字 → 編輯（quick_text.tsv），一行寫「代碼<Tab>文字」，例如 addr<Tab>台北市信義區…。\n"
     L"在中文模式打代碼（像打英文一樣），清單就會列出它的文字：選字鍵或 Enter 換成文字，Esc 保留原本的英文，繼續打字也不受影響。\n"
     L"沒有代碼的行只出現在符號選單（` 鍵）的「快捷文字」分類。存檔後下一次按鍵就會套用。"},
    {kSymbols, L"括號自動配對",
     L"括號 配對 自動 右括號 補上 跳過 引號 半形 英文 「」 （） 【】 『』 ( ) [ ] { } \" pair bracket quote auto close",
     L"打左括號（「 （ 【 『 《 〈 等）時自動補上右括號，游標停在中間；打右括號時會跳過補上的那個；"
     L"括號裡還沒打字時按 Backspace 會一起刪掉。\n"
     L"中文半形、英數半形與全形也一樣：( [ { \" 會一次打出 () [] {} \"\"（全形為（）［］｛｝＂＂），"
     L"中文模式的 ' 也成對；英數模式的 ' 不配對（don't）。傳統 Win32 程式（例如舊版記事本）的英數模式不配對。"
     L"可在設定「標點與全形」關閉。"},

    // ---- special input
    {kSpecial, L"中英混打",
     L"英文 英打 混打 中英 單字 hello iphone 大寫 Shift 自動 判斷 漏聲調 english mixed",
     L"中文模式下可以直接打英文：內建 4.6 萬詞英文詞典與字符模型，拼不成注音的字母會自動變成英文（例如 hello、gpt4、pixel4），"
     L"按空白輸出「單字＋空格」；按 Shift＋字母開始大寫單字（iPhone、eBay、macOS），會先進組字區，按 Enter 送出。\n"
     L"還沒組成字時，單一字母鍵先當小寫英文、符號鍵先當符號：s ＋ Enter ＝ s、s ＋ ↑ ＝ ㄋ；想改成先當注音，到設定「智慧輸入」關閉「單鍵優先輸入英數」。\n"
     L"英文後面直接打中文時，按聲調鍵會切回中文（release對吧、hello是、check一下）；英文後面緊接一聲字按空白時，"
     L"2 鍵與 3 鍵一聲字都會自動拆開（hello天、hello書、iphone機）。打中文漏按聲調（sucl3、rupwu0 ）也會自動救回。\n"
     L"無一聲漢字的短英文（so、go、a、e）按空白自動轉英文；連續打英文時（sign up、oh no、open ai、new ui）也會保持英文。"
     L"單打重疊短英文（up、ai、ui、vm）按 ↓ 選取後下次自動提前；網址、Email、登入帳號欄位會自動暫切英文（按 Shift 可臨時切回中文）。"
     L"送出過的自訂英文詞也會記住（私密欄位不記錄）；在任何英文上按 ↓ 都可以改用注音解讀；反過來，英文按鍵被轉成中文時，按 ↓ 清單也有原本打的按鍵。學號、編號（b12345678、410512345、room204）保持原樣，後面可以直接接中文。可在設定「智慧輸入」關閉。\n"
     L"注意：純小寫自動判英文與「免打聲調輸入」互不相容；同時開啟免打聲調時，僅保留 Shift＋字母大寫開頭英文。"},
    {kSpecial, L"輸入數字",
     L"數字 號碼 年份 金額 價錢 電話 2025 3 4 6 7 數字鍵 優先數字 小數 千分位 number digit",
     L"剛按第一排數字鍵時（一般與免打聲調模式皆適用）組字區先顯示數字，一旦補上其他注音鍵或聲調即自動轉中文；拼不成字的數字（2025、100、3.14、1.5、2.5、1,000、753）、"
     L"沒有注音時單按 3、4、6、7，以及 1043、1045＋Enter、2840＋Enter 皆自動輸出完整數字（關閉中英混打時小數點與千分位同樣有效，並保護 2.＝都、5.＝周）。\n"
     L"能拼成字音的數字鍵（0＋空白＝安、10＋空白＝班、94＝愛）預設維持中文，按 ↓ 可選數字、中文大寫或合併相鄰純數字音節（如 9420）；若在設定「智慧輸入」開啟"
     L"「獨立數字按空白優先輸出數字」，開頭單打或接在中文後但未組成多字詞的數字（如 第 10、我 18）按空白即直接輸出數字（能成詞的「上班」「買單」維持中文）。"},
    {kSpecial, L"中文數字與大寫數字",
     L"中文數字 大寫 國字 壹 貳 參 支票 金額 一百二十三 千分位 全形數字 number chinese",
     L"打數字後在數字上按 ↓，候選清單列出其他寫法：12345 → 一萬二千三百四十五、壹萬貳仟參佰肆拾伍、12,345、１２３４５；"
     L"小數 3.14 → 三點一四。"},
    {kSpecial, L"輕聲字",
     L"輕聲 這個 本調 ˙ 的 了 嗎 桌子 light tone",
     L"「這個」「桌子」等輕聲字，照本調打（ㄓㄜˋ ㄍㄜˋ）也能選對；打輕聲仍然最優先。可在設定「智慧輸入」關閉。"
     L"關閉後，照字本身的聲調打（上面 ㄕㄤˋ ㄇㄧㄢˋ）與疊字（試試看 ㄕˋ ㄕˋ ㄎㄢˋ）仍然可以。"},
    {kSpecial, L"免打聲調輸入",
     L"免打聲調 不打聲調 無聲調 省略聲調 免聲調 toneless",
     L"在設定「智慧輸入」開啟「免打聲調輸入」（預設關閉）後，連續輸入大千注音不必按聲調鍵，引擎會以符號級音節格圖結合三連語言模型與神經網路自動切分音節並選字（例如 ㄕㄨㄛㄇㄣ 自動切為「是我們」）。\n"
     L"隨時可補按聲調鍵（3 4 6 7）或空白鍵（一聲）鎖定該音節聲調並強制斷音；沒有未鎖定音節或再按一次空白會輸入空白。按 ↓ 打開候選清單，清單中也會列出跨音節切分的詞彙。\n"
     L"注意：本功能與「中英混打」的純小寫自動判英文互不相容——開啟後純小寫不再自動判為英文，僅保留 Shift＋字母大寫開頭（例如 MacBook、Hello）直接中英混打，其餘英文單按 Shift 切換。"},
    {kSpecial, L"台與臺",
     L"台 臺 台灣 臺灣 台北 舞台 平台 異體字 寫法",
     L"預設出「台」（台灣、台北、舞台），候選清單也只列一次。想照辭典寫法出「臺」，到設定「智慧輸入」關閉「用『台』不用『臺』」。"},
    {kSpecial, L"Emoji",
     L"emoji 表情 表情符號 顏文字 貼圖 笑臉 哈哈 讚 愛心 😀 👍",
     L"候選清單第一頁會出現與詞語相關的 Emoji，例如「哈」→ 😂、「讚」→ 👍；選了會取代該詞。"
     L"Emoji 不佔選字鍵：數字鍵只對應文字候選，Emoji 排在文字下面一列（橫式時在第二行），用方向鍵或滑鼠選；"
     L"想讓 Emoji 也有號碼，到設定「候選字視窗」關閉「Emoji 不佔選字鍵」。整個 Emoji 候選可在設定「智慧輸入」關閉。"},
    {kSpecial, L"輸出簡體字",
     L"簡體 简体 繁簡 轉換 大陸 簡體中文 simplified chinese",
     L"設定「智慧輸入」→ 輸出簡體字，或在工作列「中／英」按右鍵 → 輸出簡體字。照常打注音、看繁體候選，送出時轉成簡體"
     L"（字的轉換，使用 OpenCC 對照表；不會把「軟體」改成「软件」這類用詞）。"},
    {kSpecial, L"量詞與數字",
     L"量詞 個 各 本 張 隻 次 數字 後面 30個 十年 measure word",
     L"數字（含半形、全形與中文數字，如 30、１０、十）後面的字會優先選量詞，例如 30 後打 ㄍㄜˋ 是「個」不是「各」。"},
    {kSpecial, L"聯想詞",
     L"聯想 接著 下一個詞 預測 自動完成 推薦 Shift 數字 suggestion predict",
     L"按 Enter 送出後，會列出常接在後面的詞（例如「謝謝」→ 你、您、大家），用 Shift＋選字鍵選取，可以一直接下去；"
     L"直接繼續打字或按其他鍵就會關閉。預設關閉，在設定「智慧輸入」開啟。"},

    // ---- words and learning
    {kWords, L"自訂詞彙",
     L"自訂詞 新增詞 加詞 造詞 自訂字 人名 地名 專有名詞 公司 詞庫 刪除詞 刪詞 優先 預設 選錯 user words dictionary",
     L"設定「詞彙與學習」→ 新增詞彙：輸入詞（或單一個字）與注音（注音可留空，或打注音符號、大千按鍵如 su3cl3），按「加入」。"
     L"清單中的詞可以刪除。\n也可以在候選字上按右鍵 →「加入自訂詞彙」。\n"
     L"加入的詞會優先：打相同注音時預設就是它（例如加入「選字」後，ㄒㄩㄢˇ ㄗˋ 不再出「選自」），只有前後文明顯不合時才會出別的；"
     L"候選清單也排第一，游標在詞的開頭或結尾都會列出。加入的單一個字：單獨打那個音時預設就是它，在句子裡由前後文決定。"},
    {kWords, L"選字學習",
     L"學習 記住 排序 習慣 順序 自動 調整 智慧 learn",
     L"你選過的字詞會排在前面，送出的句子也會學習詞語的接續（例如「這個」常接「問題」）。\n"
     L"從清單改選的詞（兩個字以上）送出後，之後打同樣的注音，不論在哪一句都先用它（例如在「上一下貢品」改成供品後，「給我ㄍㄨㄥˋ ㄆㄧㄣˇ」也是供品），只有前後文明顯需要別的詞時才換；再改選別的詞就以最後一次為準。\n"
     L"學習紀錄只存「哪幾個詞接在一起、出現幾次」，依內容排序、不記錄打字的先後，並有數量上限；密碼欄位不學習。"
     L"設定「詞彙與學習」→「根據選字調整候選順序」可以關閉，關閉時不記錄也不套用。"},
    {kWords, L"單字的預設選擇",
     L"單字 預設 上次 記住 同音字 單打",
     L"從清單選了某個字並送出後，下次單獨打同一個音時，預設就是那個字。"},
    {kWords, L"清除學習紀錄",
     L"清除 重設 歸零 忘記 刪除 學習 紀錄 選錯 reset clear",
     L"設定「詞彙與學習」可以分別清除「選字紀錄」與「整句學習」。\n"
     L"只想讓某一個詞不再優先：在候選字上按右鍵 →「清除學習紀錄」，只清除這個詞的選字次數、改選紀錄與整句學習，其他詞與自訂詞彙不受影響。\n"
     L"要把自訂詞刪掉：在它上面按右鍵 →「從自訂詞彙刪除」，或到設定「詞彙與學習」刪除。"},
    {kWords, L"選取文字加入自訂詞彙",
     L"選取 Shift 方向鍵 加入 自訂詞 新增詞 整句 常用句 select add word",
     L"由設定「詞彙與學習」的「選取組字區的字加入自訂詞彙」控制（預設開啟）。打字還沒送出時，按 Shift＋← 或 Shift＋→ "
     L"選取組字區的字（反白、粗底線，候選字視窗的位置顯示「選取：○○」），按 Enter 照常送出，同時把選取的字以你打的注音加入自訂詞彙（多音字也正確），"
     L"候選字視窗的位置會短暫顯示「已加入自訂詞彙」。只收中文字、最多 12 個字；按 ← → 或 Esc 取消選取。"
     L"已送出的字可以先按 Ctrl＋Alt＋R 拉回組字區再選取。開始搜尋等沙盒程式不能寫入，所以不提供。"},
    {kWords, L"匯出、匯入與換電腦",
     L"資料夾 備份 還原 匯出 匯入 檔案 appdata 搬家 換電腦 設定檔 export import backup restore",
     L"設定「詞彙與學習」→ 匯出：選一個資料夾（例如隨身碟或雲端硬碟），會建立「Zhuin 備份 日期」，"
     L"包含設定、自訂詞彙、快捷文字、各程式的中英模式與學習紀錄。\n"
     L"在另一台電腦按「匯入」選那個資料夾即可還原；目前的資料會先另存在使用者資料夾的 before-import。"
     L"所有資料都在 %APPDATA%\\Zhuin。"},
    {kWords, L"匯入詞彙清單",
     L"匯入 詞彙 清單 詞庫 文字檔 txt csv 大量 批次 人名 import word list",
     L"設定「詞彙與學習」→ 匯入詞彙清單：選一個文字檔（UTF-8、UTF-16 或 Big5），一行一個詞；"
     L"詞後面可以加 Tab、逗號或空白再寫注音（注音符號或大千按鍵），沒寫就自動判斷讀音。已有的詞會略過。"},

    // ---- install and system
    {kSystem, L"軟體更新",
     L"更新 升級 新版本 自動更新 檢查更新 靜默安裝 下載 頻率 連網 網路 隱私 update upgrade version",
     L"設定「軟體更新」→「立即檢查」看有沒有新版本。自動更新預設關閉，可以選「自動檢查更新」、「自動檢查並下載」或"
     L"「自動檢查、下載並靜默安裝」，並設定每天、每週、每兩週、每月或自訂 1–90 天檢查一次。\n"
     L"靜默安裝不顯示視窗，也不關閉程式；重新開機後，所有程式都會用新版。\n"
     L"輸入法本身不連網；只有更新程式會連到 GitHub，不傳送你輸入的內容。"},
    {kSystem, L"切換輸入法與設為預設",
     L"Win+Space 切換 預設 輸入法 鍵盤 鍵盤清單 新增鍵盤 消失 不見 default keyboard",
     L"按 Win＋Space 在輸入法之間切換。設定「一般」→「設為預設輸入法」讓新開的視窗預設使用 Zhuin；"
     L"如果鍵盤清單裡沒有 Zhuin，按「加入鍵盤清單」。"},
    {kSystem, L"工作列「中／英」",
     L"工作列 中 英 圖示 指示 右鍵 選單 taskbar indicator",
     L"左鍵：切換中文／英文。右鍵：切換中文標點、全形、簡體輸出，或開啟編輯自訂詞彙與設定。"},
    {kSystem, L"每個程式記住中英模式",
     L"程式 記住 中英 模式 終端機 cmd powershell vscode 程式碼 預設英文 terminal editor per app",
     L"在某個程式切換中／英後，下次開啟同一個程式會沿用。終端機與程式編輯器（cmd、PowerShell、Windows Terminal、"
     L"VS Code、Visual Studio、JetBrains 等）沒切換過時預設英文。可在設定「一般」關閉，關閉後一律用「預設為中文模式」。"},
    {kSystem, L"密碼欄位",
     L"密碼 password pin 安全 隱私 無痕 私密 不記錄 privacy secure",
     L"在密碼與 PIN 欄位中，Zhuin 不組字，按鍵原樣送給程式，也不學習。標示為私密的欄位（例如部分瀏覽器的無痕模式）"
     L"照常打字但不記錄學習。"},
    {kSystem, L"開始搜尋、設定與市集 App",
     L"開始 搜尋 開始功能表 設定 市集 store uwp app 全螢幕 遊戲 候選字 不見 ui-less",
     L"Zhuin 已註冊可在開始搜尋、Windows 設定與市集 App 中使用；全螢幕遊戲等自己畫候選字的程式，"
     L"可以透過 TSF 的 UI 元素取得候選字（此時 Zhuin 不顯示自己的視窗）。"
     L"這些沙盒程式也會使用自訂詞彙與設定（設定「詞彙與學習」→「在開始搜尋與市集 App 使用自訂詞彙」，預設開啟）；"
     L"它們只能讀取，所以學習紀錄與快捷文字不會在那裡更新或使用。"},
    {kSystem, L"設定視窗",
     L"設定 Mica 文字大小 字太小 背景 透明 深色 還原 預設值 即時 F1 settings",
     L"所有設定改了立即生效；文字大小跟隨 Windows「協助工具 → 文字大小」；Windows 11 可使用 Mica 半透明背景"
     L"（在「一般」可關閉）；「一般」→「還原預設值」回到初始設定。按 F1 隨時打開說明。"},
    {kSystem, L"更新到新版",
     L"更新 新版 下載 版本 升級 update upgrade download",
     L"取得新版 MSI 後雙擊安裝，會自動取代舊版，設定與學習紀錄都會保留；不需要關閉其他程式。"
     L"安裝完成按「完成」時，會列出還在使用舊版的程式：支援自動重新啟動的程式（例如 Office）詢問後自動重開；"
     L"檔案總管、工作列與開始功能表不會被關閉，下次登入後使用新版；"
     L"其他已開著的程式，安裝程式會列出名稱，關閉再打開後生效。設定「關於」會顯示目前的版本。"},
    {kSystem, L"解除安裝",
     L"解除安裝 移除 刪除程式 卸載 清除 註冊表 uninstall remove purge",
     L"開始功能表 Zhuin →「解除安裝 Zhuin」、設定「關於」→ 解除安裝，或 Windows 設定 → 應用程式 → Zhuin 注音輸入法。不需要關閉其他程式。"
     L"解除安裝的第一步可選擇保留個人化資料（設定檔、自訂詞彙、快捷文字與學習紀錄），或選擇不保留並將所有資料夾、檔案與註冊表規則永久刪除。"},
};

// Lower case, full-width ASCII as half-width; spaces and most punctuation dropped.
std::wstring Normalize(const std::wstring& s) {
  std::wstring out;
  for (wchar_t c : s) {
    if (c >= 0xFF01 && c <= 0xFF5E) c = static_cast<wchar_t>(c - 0xFEE0);
    if (c == L' ' || c == 0x3000 || c == L'\n' || c == L'\t') continue;
    if (c == L',' || c == L'.' || c == L'?' || c == L'!' || c == L'"') continue;
    if (c == L'，' || c == L'。' || c == L'、' || c == L'；' || c == L'：' || c == L'「' || c == L'」' || c == L'（' || c == L'）')
      continue;
    out += static_cast<wchar_t>(towlower(c));
  }
  return out;
}

std::vector<std::wstring> Words(const std::wstring& s) {
  std::vector<std::wstring> out;
  std::wstring cur;
  for (wchar_t c : s + L" ") {
    if (c == L' ' || c == 0x3000 || c == L'\n') {
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  return out;
}

bool IsAsciiWord(const std::wstring& s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](wchar_t c) { return c < 0x80 && iswalnum(c); });
}

// Typing mistakes between two words: insertions, deletions, substitutions and swapped
// neighbours (optimal string alignment distance) using O(m) flat rows.
size_t EditDistance(const std::wstring& a, const std::wstring& b) {
  const size_t n = a.size(), m = b.size();
  if (n == 0) return m;
  if (m == 0) return n;
  std::vector<size_t> prev2(m + 1), prev1(m + 1), cur(m + 1);
  for (size_t j = 0; j <= m; ++j) prev1[j] = j;
  for (size_t i = 1; i <= n; ++i) {
    cur[0] = i;
    for (size_t j = 1; j <= m; ++j) {
      size_t best = std::min({prev1[j] + 1, cur[j - 1] + 1, prev1[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
      if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
        best = std::min(best, prev2[j - 2] + 1);
      }
      cur[j] = best;
    }
    prev2.swap(prev1);
    prev1.swap(cur);
  }
  return prev1[m];
}

struct IndexedTopic {
  std::wstring title, keys, body, cat, head;
  std::vector<std::wstring> exactKeywords;
  std::vector<std::wstring> asciiWords;
};

const std::vector<IndexedTopic>& TopicIndex() {
  static const std::vector<IndexedTopic> idx = [] {
    std::vector<IndexedTopic> out;
    out.reserve(kTopics.size());
    for (const HelpTopic& t : kTopics) {
      IndexedTopic it;
      it.title = Normalize(t.title);
      it.keys = Normalize(t.keywords);
      it.body = Normalize(t.body);
      it.cat = Normalize(t.category);
      it.head = it.title + it.keys;
      for (const std::wstring& k : Words(t.keywords)) {
        std::wstring kn = Normalize(k);
        if (!kn.empty()) it.exactKeywords.push_back(kn);
      }
      for (const std::wstring& k : Words(std::wstring(t.keywords) + L" " + t.title)) {
        std::wstring kn = Normalize(k);
        if (IsAsciiWord(kn)) it.asciiWords.push_back(std::move(kn));
      }
      out.push_back(std::move(it));
    }
    return out;
  }();
  return idx;
}

// How well one normalized query word matches an indexed topic.
double ScoreWord(const IndexedTopic& t, const std::wstring& w) {
  if (w.empty()) return 0;
  if (t.title.find(w) != std::wstring::npos) return t.title.rfind(w, 0) == 0 ? 130 : 100;
  for (const std::wstring& k : t.exactKeywords)
    if (k == w) return 95;  // a keyword exactly
  if (t.keys.find(w) != std::wstring::npos) return 85;
  if (t.cat.find(w) != std::wstring::npos) return 45;
  if (t.body.find(w) != std::wstring::npos) return 40;
  double score = 0;
  // Typos in English words: "grek" -> greek, "emjoi" -> emoji.
  if (IsAsciiWord(w) && w.size() >= 3) {
    const size_t allowed = w.size() >= 6 ? 2 : 1;
    for (const std::wstring& kn : t.asciiWords) {
      if (kn.size() + 2 < w.size()) continue;
      // also against the start of longer words ("emoj" for "emoji")
      const bool close = EditDistance(w, kn) <= allowed ||
                         (kn.size() > w.size() && EditDistance(w, kn.substr(0, w.size())) <= 1);
      if (close) {
        score = 60.0;
        break;
      }
    }
  }
  // Letters in common mean nothing for English words: only whole words or typos count.
  if (IsAsciiWord(w)) return score;
  // Characters in common, wherever they are ("刪詞" -> 自訂詞彙 / 刪除詞).
  size_t inHead = 0, inBody = 0;
  for (wchar_t c : w) {
    if (t.head.find(c) != std::wstring::npos) ++inHead;
    else if (t.body.find(c) != std::wstring::npos) ++inBody;
  }
  const double cover = static_cast<double>(inHead) / w.size(), coverAll = static_cast<double>(inHead + inBody) / w.size();
  if (w.size() >= 2 && cover >= 0.5) score += 55 * cover;
  else if (w.size() >= 2 && coverAll >= 0.6) score += 20 * coverAll;
  // Two-character pieces in common.
  for (size_t i = 0; i + 1 < w.size(); ++i) {
    const std::wstring bi = w.substr(i, 2);
    if (t.head.find(bi) != std::wstring::npos) score += 15;
    else if (t.body.find(bi) != std::wstring::npos) score += 5;
  }
  return score;
}
}  // namespace

const std::vector<HelpTopic>& HelpTopics() { return kTopics; }

std::vector<std::wstring> HelpCategories() {
  std::vector<std::wstring> out;
  for (const HelpTopic& t : kTopics)
    if (std::find(out.begin(), out.end(), t.category) == out.end()) out.push_back(t.category);
  return out;
}

std::vector<int> SearchHelp(const std::wstring& query) {
  std::vector<std::wstring> words;
  for (const std::wstring& raw : Words(query)) {
    std::wstring n = Normalize(raw);
    if (!n.empty()) words.push_back(std::move(n));
  }
  const auto& idx = TopicIndex();
  std::vector<std::pair<double, int>> scored;
  for (size_t i = 0; i < idx.size(); ++i) {
    double total = 0;
    bool all = true;
    for (const std::wstring& w : words) {
      const double s = ScoreWord(idx[i], w);
      total += s;
      if (s < 20) all = false;
    }
    // Every word should match a little; one strong match is enough for a single word.
    if (!words.empty() && total >= 30 && (all || words.size() == 1)) scored.push_back({total, static_cast<int>(i)});
  }
  std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<int> out;
  for (const auto& s : scored) out.push_back(s.second);
  return out;
}
