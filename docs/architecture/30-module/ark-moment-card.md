# 貼れる瞬間のカード（全体の決まり 10）の設計メモ（2026-11-21、未実装）
<!-- vmodel rung: OPEN -->
<!-- vmodel certs: - -->

> 「あなたが教えた言葉が、知らない誰かの問いに答えました」を、本人が選んで外の SNS に貼れるカードに。

## 1. 今あるもの（master 9844f12e を読んだ）

- 教えの包み MT_TEACH_PKT（arch/common/include/dtr.h）は origin_node と prov_head（教えた人の self/prov の id）を運ぶ。受けた B は (自分の seq, origin, prov_head) を mt_rprov_put で覚える（r3_incontext.c 6023・6065）
- B が問いに答えるとき（m_ask、4231〜）、事実が他の台からなら mt_rprov_find で教えた台が分かり、コンソールに「taught by node N」と出す（4320〜4333）。**A に知らせる道は無い**。数えるのは B の中の salience だけ（網に出さない、4304）
- 答えが中継（mind/want への答え）で来ても origin は元の教えた人のまま（5233〜）

## 2. 決めたこと（分かれ道はおすすめで決めた）

1. **B→A の知らせ「mind/used」を足す**。中身は A の fact_seq（B では mc_stamp_of、3470）と prov_head だけ。**問いの文・B の handle は入れない**（B の台の番号は網の上で見えてしまう＝限界）。B は同じ事実について**最初の 1 回だけ**送る（送った印を覚える）。B は `mind used off` で送らない
2. **A は自分が教えた事実の知らせだけを受ける**（prov_head が自分の self/prov の鎖にあるか、fact_seq が mq_lprov にあるか）。合わないものは捨てる
3. **A が残すのは事実ごとに「最初の瞬間」1 つ（日時だけ）**。2 回目からは捨てる＝数を作らない。置き場は PKERNEL_PFS_DIR の moments（記録 ark/rec とは別、原本ではない）。既定は受ける（返すのは仕組みからの反応、決まり 10）。`mind moments off` で受けない
4. **ページ**: `GET /ark/moments.json`（合言葉の後ろ、数の欄なし）と画面の 1 行「あなたが教えた『K → V』が、別の端末の問いに答えました（日時）」。「カードにする」で canvas から PNG（言葉と一文と日付だけ。handle は本人が選んだときだけ、台の番号は入れない）。貼るのは本人（保存・共有）
5. hosted だけ（r3_incontext.c はベアにも入る＝作る回は `_TK_HOSTED_LIBC_` の中に置き、crown を測る）
6. （11-29 最初の切れ）話題 mind/used は hosted の singleton（名前つき 18/20、kdds.h）。A の照合は **prov_head が自分の mq_lprov のどれかと同じ**こと（stamp は B の側で Lamport により動きうるので使わない）。B の送った印は RAM だけ。試験 run_moment.sh の頭に印字の形を固定した。M7（ページとカード）は次の切れ
7. （11-29 二つ目の切れ＝M7・M9）`GET /ark/moments.json` は合言葉の後ろだけ（同意・鍵の控えの門は通さない＝瞬間は記録ではない）。中身は key・value（事実がいま持つ値、列から出たら ""）・at だけ。画面は「わたしの記録」の中に 1 行ずつと「カードにする」（1080×1080 の PNG、文は mo_line と同じ、handle は入れない＝本人が選ぶ形は次）。陰性 `-DMOMENT_NC_COUNT`（views の欄→M7 赤）。M9＝A と B の両方を再起動して B がもう一度知らせる→A は again（監査-244 の穴）。canvas の絵そのものは DOM の試験（tests/web、Playwright）で見ていない＝限界
8. （11-29 三つ目の切れ＝M10・MU-KEY）value は「答えた時の値」に変えた（文が「あなたが教えた『K → V』が答えました」なので、その時の V。書き換えた後も・列から出た後も残る）。MU_REC の空きの 2 バイト（val・has_val）に持つ＝大きさ 12 B は同じ、M10 より前のファイルは has_val 0 で今の値を出す。陰性 `-DMOMENT_NC_VALUE_NOW`（M10 赤）。MU-KEY: mu_load は語彙の外の key の行を捨てる（壊れたファイルで落ちない、tests/host/run_moment_badfile.sh）

9. （12-06、#50 の 3＝枝 test/ark-card-png。試験だけ、ページは変えない）入口の通し試験 tests/web/ark_entry_dom.py の A8・A10 の後に A11: 瞬間のファイルを試験が書いて（形は run_moment_badfile.sh と同じ）、「わたしの記録」の 1 行（A11-row）と「カードにする」の PNG（A11-card＝1080×1080・本文の明るい画素・2 行以上・足の行）を見る。陰性 nc-card-blank（本文を描かない→A11-card 赤）・nc-mo-none（取った瞬間を捨てる→A11-row 赤）。素の腕の PNG は /tmp/ark_dom_card_plain.png に残る。**人の目で見た所見（12-06）**: 行頭に「、」が来る、日付「2025」が行をまたいで割れる（1 文字ずつの折り返しのため。英語（ARK_DOM_LOCALE=en-US）も見た: 「device」が de/vice に割れ、行頭に「,」）＝画素の検査では見えない、直しは別の項目
10. （12-07、CARD-WRAP＝枝 fix/card-wrap）折り返しを「切れない塊」で: 漢字かなは 1 字、それ以外は空白までの塊（単語・「2025/11/30」）、閉じ句読点は前へ・開き括弧は後ろへ付ける（moPieces・moWrap）。1 行より長い塊だけ字で切る。試験 A11-wrap（ja・en の両方を fillText を記録して: 字が落ちない・行頭に閉じ・行末に開き・英数の塊を切らない・幅 920）は直す前に赤、陰性 nc-wrap-char で赤。限界: 「sun →｜white」のように矢印が行末に残る、全角の「（」が行頭で字下げに見える、右から書く言葉は見ていない
11. **監査-260（12-07 01:40 の回）: 9・10 は限界つき PASS。** 合わせた木（master dbd8a9ae＋3 枝）で run_ark_entry_dom.sh 12 腕 ALL PASS、陰性は狙いの検査が赤（nc-card-blank は A11-wrap も赤＝描く行が 0）。監査者の壊し: 閉じ句読点を前に付けない→A11-wrap 赤（ja 行頭「、」）、幅を 980 に→A11-wrap 赤（wide 979）。素の腕の絵を Read で見た（3 行・禁則どおり・足の行）。限界: 試験の文は 1 つだけ＝「開き括弧を後ろへ」は行末に開き括弧が来ない文なので、外しても赤にならない見込み（害は見た目だけ＝枝にしない）

## 3. 合否（作る前に固定。`tests/host/run_moment.sh`、2 台＋中継、ページは tests/web）

- **M1** A が K→V を教え、B が K を問い A の事実で答える→ A に `[moment] first: K` が 60 秒以内
- **M2** B が K をもう 2 回問う→ B の送った知らせは 1 通、A の moments は 1 行のまま
- **M3** 知らせの包みに問いの文と B の handle が無い（B に handle を名乗らせて、A の受けた包みを走査）
- **M4** B が自分で教えた事実で答えた→ 知らせなし
- **M5** A が K を教えていないのに偽の知らせ（K と適当な prov）を送る→ A は残さない
- **M6** `mind moments off` の A は残さない／`mind used off` の B は送らない
- **M7** moments.json と画面に数・順位の語が無い（A5 と同じ語の一覧）。カードの文に台の番号が無い
- 陰性: `-DMOMENT_NC_EVERY`（毎回送る→M2 赤）・`-DMOMENT_NC_LEAK`（handle を入れる→M3 赤）・`-DMOMENT_NC_ANY`（照合しない→M5 赤）

## 4. 限界

- B の台の番号は網で見える。知らせに署名は無い＝偽の「瞬間」は作れる（数が無いので得は小さい）
- A が止まっている間の知らせは失う（送り直さない）＝その事実の瞬間は残らない
- 「知らない誰か」かは確かめない（同じ人の 2 台目でも瞬間）
