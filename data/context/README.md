# 含前文的評測集

每行：`讀音<TAB>正解<TAB>游標前的文字`。`zhuin eval` 會把第三欄當成文件中已有的前文。題目為 Zhuin 自編（GPL-3.0-only），不取自任何文章，也不可放進訓練語料。

| 檔案 | 題數 | 用途 |
|---|---:|---|
| `pronoun_dev.tsv` | 58 | 他／她／它，開發與調參用 |
| `pronoun_test.tsv` | 77 | 他／她／它，驗收用，不可拿來調參 |
| `homophone.tsv` | 40 | 一般同音字（再／在、化石／畫質…） |

```bash
target/release/zhuin eval --model model --test data/context/pronoun_test.tsv --tai --rerank model/rerank
# 自然文本：論壇集 10 字以上的子句切半，前半當前文、轉換後半
target/release/zhuin eval --model model --test data/forum/ptt.tsv --split-context --tai --rerank model/rerank
```

注意：
- 題目刻意平均分配性別，並含干擾題（「我姐姐的男朋友…」），比例不等於真實文章，分數只適合做前後比較，不代表日常準確率。
- 線索詞表與題目由同一位作者撰寫，分數會偏樂觀；自然文本的效果以論壇集切半的結果為準。
- 讀音由詞庫產生後人工修正。
