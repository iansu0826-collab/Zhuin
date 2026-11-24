# 社群風格測試集

每份 2,000 個子句（4–20 個中文字，去重、去掉含簡體專用字或粵語用字的子句），只用來評測，不放進訓練語料。

| 檔案 | 來源（Hugging Face 資料集） | 資料集授權 | 內容 |
|---|---|---|---|
| `ptt.tsv` | `yuhuanstudio/PTT-pretrain-zhtw`（`ppt_pretrain.json`） | Apache-2.0 | PTT 各板文章內文（去掉引言 `:`／`※` 行與網址） |
| `gossip.tsv` | `Riyuechang/PTT-Corpus-100K_Gossiping-1400-39400` | Apache-2.0 | PTT 八卦板標題與推文 |
| `dcard.tsv` | `iddle/dcard_conversations` | MIT | Dcard 留言 |

讀音：`tools/reread_testset.py`（pypinyin，再以詞庫中 2 字以上的詞讀音覆蓋；jieba `dict.txt.big` 斷詞）。

注意：
- 讀音由程式產生，有雜訊；原文是網友打的字，本身含錯字（「可杯」「啥阿」），這些句子不可能全對。
- 文章原文的著作權屬於原作者；這裡只收短子句，供評測用。
- 無法確認這些文字是否也出現在 CC-100 訓練語料中（CC-100 爬過的網頁可能含 PTT），結果可能略為樂觀。
