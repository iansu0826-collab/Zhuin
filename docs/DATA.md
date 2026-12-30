# 資料來源與建置流程

## 來源與授權（請自行確認後再散布模型）

| 資料 | 用途 | 授權注意 |
|---|---|---|
| 教育部《重編國語辭典修訂本》 | 詞彙與讀音（詞庫骨架、`syllables.txt`） | 官方以 CC BY-ND 3.0 台灣釋出（[dict.revised.moe.edu.tw](https://dict.revised.moe.edu.tw/)）。g0v/moedict-data 的 README 引述教育部解釋：改作限制的標的是文字資料本身，不限制格式轉換及後續應用；本專案只取詞與讀音，仍建議自行確認後再散布詞庫檔 |
| 維基百科／維基新聞繁中 dump（含 HF `wikimedia/wikipedia` `20231101.zh`） | 語料（詞頻、bigram、ZLM1 蒸餾） | CC BY-SA 4.0，衍生模型需標示來源、修改說明並以相同方式（或單向相容之 GPL-3.0）分享 |
| CC-100 繁體網頁語料 | 語料（口語與網頁詞頻） | Common Crawl 使用條款；模型只含詞表、讀音與 n-gram 統計，不含原文 |
| jieba（`fxsjy/jieba`） | 離線斷詞與常用詞補充 | MIT（僅建置詞庫時使用，未打包進執行檔） |
| `pypinyin` 與 Unicode Unihan | 離線罕用字與擴充詞讀音標註（`add_missing_chars.py` 等） | `pypinyin` 為 MIT；Unicode Unihan 讀音資料採 Unicode License v3（Unicode-3.0） |
| Unicode CLDR 繁中註解 | Emoji 候選關鍵字（`emoji_zh_tw.tsv`） | Unicode License v3（見 `crates/zhuin-core/data/emoji_LICENSE.txt`） |
| FrequencyWords（Hermit Dave / OpenSubtitles 2018） | 內嵌英文詞頻表與字符模型（`english_words.txt`、`english_trigrams.bin`） | CC BY-SA 4.0（見 `crates/zhuin-core/data/english_LICENSE.txt`） |
| OpenCC 簡繁轉換表 | 簡體中文輸出對照（`crates/zhuin-core/data/t2s/`） | Apache-2.0（全文見 `crates/zhuin-core/data/t2s/LICENSE.txt`） |
| 繁中論壇語料（HF：`yuhuanstudio/PTT-pretrain-zhtw`、`Riyuechang/PTT-Corpus-100K_Gossiping-1400-39400`、`iddle/dcard_conversations`） | ZLM1 階段一蒸餾語料（嚴格隔離評估句）與離線評測（`data/forum/`） | 資料集標示為 Apache-2.0 / MIT（見 `data/forum/README.md`；原文著作權屬原發文者，交付模型不含原文） |
| libchewing 詞庫（可選） | 補充詞頻（未使用於交付模型） | LGPL／GPL 系列；本專案已採用 GPL-3.0 |
| CKIP Lab `ckiplab/gpt2-base-chinese`（[ckip-transformers](https://github.com/ckiplab/ckip-transformers)） | 蒸餾神經網路選字模型 `ZLM1`（0.15 起，`rerank.zlm`）的老師模型；0.13–0.14.1 曾直接打包 ONNX | GPL-3.0：Zhuin 整體以 GPL-3.0-only 釋出（`LICENSE`）。0.15 起由純 Rust 原生推論，不再需要 ONNX Runtime 或 VC++ 執行階段 |
| （舊版 0.13–0.14.1 歷史留存）ONNX Runtime 1.32＋VC++ 執行階段 14.44 | 僅舊版 ONNX 模式需要 | MIT（ONNX Runtime）／VS 可轉散發檔案（VC++ Redist） |

完整的軟體授權、資料來源與 Rust 相依套件版權聲明統一彙整於根目錄 [THIRD_PARTY_NOTICES.txt](../THIRD_PARTY_NOTICES.txt)（亦隨 MSI 安裝至 `licenses\THIRD_PARTY_NOTICES.txt`）。

結果見 [BASELINE.md](BASELINE.md)。

## 步驟

```bash
mkdir -p data/raw data/build
# 1. 取得原始資料
git clone --depth 1 https://github.com/g0v/moedict-data && xz -dc moedict-data/dict-revised.json.xz > data/raw/dict-revised.json
curl -O --output-dir data/raw https://dumps.wikimedia.org/zhwiki/latest/zhwiki-latest-pages-articles1.xml-p1p187712.bz2
curl -O --output-dir data/raw https://dumps.wikimedia.org/zhwikinews/latest/zhwikinews-latest-pages-articles.xml.bz2
pip install opencc-python-reimplemented pypinyin
python3 tools/extract_wiki.py data/raw/zhwiki-latest-pages-articles1.xml-p1p187712.bz2 > data/raw/zhwiki.txt
python3 tools/extract_wiki.py data/raw/zhwikinews-latest-pages-articles.xml.bz2 > data/raw/news.txt
python3 tools/build_lexicon_moe.py data/raw/dict-revised.json > data/build/lexicon.tsv
# 2. 語料前處理，並切出 held-out（每 200 行取 1 行）
python3 tools/prepare_corpus.py --s2t --heldout-every 200 --heldout-out data/build/heldout.txt \
    data/raw/zhwiki.txt data/raw/news.txt > data/build/corpus.txt
# 2b. （全量）其餘維基分檔 2–6：下載、抽取、轉繁體，4 平行約 10 分鐘，輸出 data/build/wiki_part_*.txt
tools/build_wiki_parts.sh 4
cat data/build/corpus.txt data/build/wiki_part_*.txt > data/build/corpus_full.txt
# 3. 以 held-out 產生評測集（pypinyin 讀音有雜訊，建議抽查）
python3 tools/make_testset.py data/build/heldout.txt > data/build/test_all.tsv
shuf -n 3000 data/build/test_all.tsv > data/build/test.tsv
# 3b. jieba 斷詞（效果較好；詞庫最大匹配也可，但略差）
curl -o data/raw/dict.txt.big https://raw.githubusercontent.com/fxsjy/jieba/master/extra_dict/dict.txt.big
pip install jieba   # 若 setup.py 建置失敗，可下載 sdist 解壓後用 PYTHONPATH 指向（純 Python）
python3 tools/segment_corpus.py --dict data/raw/dict.txt.big --lexicon data/build/lexicon.tsv \
    data/build/corpus_full.txt > data/build/corpus_full_seg.txt   # 若只用第 1 分檔，輸入換成 corpus.txt
# 4. 訓練與評測
target/release/zhuin train --lexicon data/build/lexicon.tsv --corpus data/build/corpus_full_seg.txt --out model   # 預設剪枝 --trigram-min 2 --bigram-min 2 --ctx-min 2；全設 1 最準但約 850 MB
target/release/zhuin eval  --model model --test data/build/test.tsv --verbose
target/release/zhuin eval  --model model --test data/build/test.tsv --order 2   # bigram 對照
```

## 已知限制（之後要改進）

- 斷詞：訓練時若行內含空格即視為已斷詞（`tools/segment_corpus.py` 產出）；否則用詞庫最大匹配。
- 多音詞的各讀音以平均分攤語料次數；要正確分配需「帶讀音標註」的語料。
- 詞庫不含新詞與專有名詞，需從語料或使用者詞典補充。


## 口語語料與詞庫擴充（v5 之後）

```bash
# CC-100 繁體網頁語料（5.3 GB 壓縮；取前 ~1.1 GB 即可，xz 截斷的串流可直接解壓）
curl -r 0-1100000000 -o data/raw/cc/zh-Hant.part.xz https://data.statmt.org/cc-100/zh-Hant.txt.xz
xz -dc data/raw/cc/zh-Hant.part.xz | head -c 3200000000 | \
  python3 tools/prepare_cc100.py --out data/build/corpus_cc.txt --heldout data/build/heldout_cc.txt --every 400 --jobs 4
# 以 jieba 詞表補口語常用詞，並產生詞頻先驗（需 pip install pypinyin opencc-python-reimplemented）
python3 tools/build_jieba_lexicon.py --jieba data/raw/dict.txt.big --lexicon data/build/lexicon.tsv --min-freq 40 \
  --out-lexicon data/build/lexicon_ext.tsv --out-prior data/build/prior.tsv
# 合併語料並斷詞（斷詞字典使用擴充後的詞庫）
cat data/build/corpus_full.txt data/build/corpus_cc.txt | python3 tools/segment_corpus.py \
  --dict data/raw/dict.txt.big --lexicon data/build/lexicon_ext.tsv /dev/stdin > data/build/corpus_all_seg.txt
# 訓練（交付版：剪枝 3/3/3，先驗權重 0.5）
target/release/zhuin train --lexicon data/build/lexicon_ext.tsv --corpus data/build/corpus_all_seg.txt \
  --out model --prior data/build/prior.tsv --prior-weight 0.5 --trigram-min 3 --bigram-min 3 --ctx-min 3
# 測試集：口語 held-out、單詞、回歸
python3 tools/make_testset.py data/build/heldout_cc_sample.txt > data/build/test_cc_all.tsv   # 再 shuf -n 3000
python3 tools/make_wordtest.py data/build/prior.tsv --n 1500 > data/build/test_words.tsv
target/release/zhuin eval --model model --test data/regress/colloquial.tsv --verbose
```

CC-100 的授權：「不主張擁有權，使用須遵守 Common Crawl 使用條款」。模型只含詞與 n-gram 統計，不含原文，但散布前請自行確認。

## 新詞發掘（v7）

jieba 斷詞時關掉 HMM，不認得的詞會被切成一連串單字。`tools/newword` 在這些「連續單字」中統計 2–5 字的子字串，
算出內部凝固度（最弱切分的 PMI）與左右鄰字的資訊熵；`tools/filter_new_words.py` 再篩選並用 pypinyin 標注音。

```bash
cargo build --release --manifest-path tools/newword/Cargo.toml
tools/newword/target/release/newword data/build/corpus_all_seg.txt 100 > data/build/newword_cands.tsv   # 約 8 分鐘
python3 tools/filter_new_words.py data/build/newword_cands.tsv --lexicon data/build/lexicon_ext.tsv > data/build/new_words.tsv
cp data/build/lexicon_ext.tsv data/build/lexicon_v7.tsv
awk -F'\t' '{print $1"\t"$2"\t1"}' data/build/new_words.tsv >> data/build/lexicon_v7.tsv
# --merge：在連續單字中找出這些新詞（最長優先），讓它們得到語料計數；不需要重新斷詞
target/release/zhuin train --lexicon data/build/lexicon_v7.tsv --corpus data/build/corpus_all_seg.txt \
  --out model --prior data/build/prior.tsv --prior-weight 0.5 --trigram-min 3 --bigram-min 3 --ctx-min 3 \
  --merge data/build/new_words.tsv
```

篩選條件（預設）：出現 ≥ 200 次、PMI ≥ 5、左右熵都 ≥ 2；繁體且經「繁→簡→臺灣繁」往返不變（擋掉語料中簡轉繁的錯字，如「密蘇裡」「幹擾」）；
不含「的／了／著」；每個字都至少出現在詞庫 3 個多字詞中（擋掉異體字，如「硏究」）；3 字以上若是既有詞的片段（林匹克 ⊂ 奧林匹克）則剔除；
不是更長候選詞的片段（更長的詞出現次數達 60% 以上）。

## 罕用字（v8）

教育部《重編國語辭典》沒有收的字（芶、兙…）與異體字條目沒有注音，原本詞庫只有 9,886 個單字。
`tools/add_missing_chars.py` 補上 Big5 全部漢字，以及 Unicode 基本區、擴充 A 區中不是簡體字的字（讀音：異體字沿用正字的讀音，其餘用 pypinyin 的 Unihan 讀音），
訓練時以 `--list-only` 標記：這些字留在詞庫、會出現在候選清單，但語料中的出現次數與先驗都不計（當作未知字），
所以排在清單最後、不會被整句選字選上（否則語料裡的「硏究」「爲」「綫」會蓋過標準字）。

```bash
python3 tools/add_missing_chars.py --moe data/raw/dict-revised.json --lexicon data/build/lexicon_v7.tsv > data/build/extra_chars.tsv
cat data/build/lexicon_v7.tsv data/build/extra_chars.tsv > data/build/lexicon_v8.tsv
target/release/zhuin train --lexicon data/build/lexicon_v8.tsv --corpus data/build/corpus_all_seg.txt \
  --out model --prior data/build/prior.tsv --prior-weight 0.5 --trigram-min 3 --bigram-min 3 --ctx-min 3 \
  --merge data/build/new_words.tsv --list-only data/build/extra_chars.tsv
```

`--list-only` 用 `data/build/list_only.tsv`：extra_chars 去掉「辭典標為異體字、但語料中比正字更常見」的字（曬 > 晒、勳 > 勛、艷、癡、茬、珏）。

## 台灣常用詞、台灣讀音、讀音分配（v9）

```bash
# 語料中 jieba 斷出、詞庫沒有的詞（≥ 2,000 次、非簡體、非片語；台／秘 的寫法照收）→ data/build/oov_words.tsv（見 BASELINE.md v9）
# pypinyin 的大陸讀音改成辭典裡的台灣讀音
python3 tools/taiwan_readings.py --moe-lexicon data/build/lexicon.tsv --moe data/raw/dict-revised.json data/build/new_words.tsv > data/build/new_words_tw.tsv
python3 tools/taiwan_readings.py --moe-lexicon data/build/lexicon.tsv --moe data/raw/dict-revised.json data/build/oov_words.tsv > data/build/oov_words_tw.tsv
cat data/build/lexicon_ext.tsv data/build/new_words_tw.tsv data/build/oov_words_tw.tsv data/build/extra_chars.tsv | awk -F'\t' '!seen[$1"\t"$2]++' > data/build/lexicon_v9.tsv
python3 tools/char_primary_reading.py --lexicon data/build/lexicon_v9.tsv --moe data/raw/dict-revised.json > data/build/char_primary.tsv
target/release/zhuin train --lexicon data/build/lexicon_v9.tsv --corpus data/build/corpus_all_seg.txt \
  --out model --prior data/build/prior.tsv --prior-weight 0.5 --trigram-min 3 --bigram-min 3 --ctx-min 3 \
  --merge data/build/new_words_tw.tsv --list-only data/build/list_only.tsv --primary data/build/char_primary.tsv
```

v8 結果：單字 9,886 → 24,133 個；Big5 13,070 個漢字只剩 兙 兡 嗧（一字兩音節的單位字）無法以單一音節輸入。
各測試集的每百字選字次數與 v7 完全相同。

## v10–v13：擴充 B 區罕用字、修正詞頻先驗（交付版 v13）

```bash
# 罕用字含擴充 B 區以後（共 38,846 個單字）→ extra_chars_v10.tsv、list_only_v10.tsv；char_primary_v10.tsv 同 v9 的做法
cat data/build/lexicon_ext.tsv data/build/new_words_tw.tsv data/build/oov_words_tw.tsv data/build/extra_chars_v10.tsv \
  | awk -F'\t' '!seen[$1"\t"$2]++' > data/build/lexicon_v10.tsv
# 詞頻先驗：jieba 同一詞列兩次取較大值；只列簡體的詞算給台灣字形；
# 簡繁寫法相同但轉換會變的詞（了解／瞭解、里／裡、台／臺）依語料中兩種寫法的比例分配（--corpus-counts：前一版模型的 lexicon.tsv）
python3 tools/build_jieba_lexicon.py --jieba data/raw/dict.txt.big --lexicon data/build/lexicon.tsv --min-freq 40 \
  --out-lexicon /tmp/unused.tsv --out-prior data/build/prior_v13.tsv --corpus-counts model_v12/lexicon.tsv
target/release/zhuin train --lexicon data/build/lexicon_v10.tsv --corpus data/build/corpus_all_seg.txt \
  --out model --prior data/build/prior_v13.tsv --prior-weight 0.5 --trigram-min 3 --bigram-min 3 --ctx-min 3 \
  --merge data/build/new_words_tw.tsv --list-only data/build/list_only_v10.tsv --primary data/build/char_primary_v10.tsv
```

改程式後先執行 `cargo build --release` 再訓練（`cargo test` 不會重建 `target/release/zhuin`）。結果見 BASELINE.md 的 v10–v13。

## 神經網路選字模型（`model/rerank/`）

現行模型是 `ZLM1`：`rerank.zlm`（29.7 MB int8，`joint-s30`）＋ `vocab.tsv`，放在 `<model資料夾>/rerank/`，打包腳本會一併放入安裝檔。訓練流程見 [tools/distill/README.md](../tools/distill/README.md)，訓練資料與洩漏掃描見 [LEAK_SCAN.md](LEAK_SCAN.md)。評測：`zhuin eval --rerank <資料夾>`，不需要額外的 cargo feature。

### 舊版 ONNX 後備（0.13–0.14.1）

```bash
# 需要 torch、transformers、onnx（PyTorch 匯出，不需要 onnxruntime）
python tools/export_gpt2_onnx.py build/model-<版本>/rerank          # rerank.onnx（fp32，473 MB）＋ rerank_vocab.txt
pip download onnxruntime==1.32.0 --no-deps --python-version 3.13 --platform win_amd64 --only-binary=:all: -d build/ort
#   從 wheel 的 onnxruntime/capi/ 取出 onnxruntime.dll 放進同一個資料夾
#   再放入 VS 的 VC/Redist/MSVC/<版本>/x64/Microsoft.VC143.CRT/ 中的
#   msvcp140.dll、msvcp140_1.dll、vcruntime140.dll、vcruntime140_1.dll
```

`shell/installer/build-msi.ps1 -Model build/model-<版本>` 看到 `rerank\` 就一併打包。評測：`zhuin eval --rerank <資料夾>`（`cargo build -p zhuin-cli --features rerank`），離線調權重：`tools/rerank_gpt2.py`。

