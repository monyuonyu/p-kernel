# B6 第 5 歩: M の 4 台（設計 12-12、実装はまだ）

## 1. なぜこれか

第 4 歩（`b6-step4.md` §7）は緑: 2 台が別々の 1.5 MB を学び単純平均すると、1 台で 2 倍の歩数と文を学んだ所（full）まで種の幅の内で届いた。§4 の次は「製品の DMN の窓へ」と「4 台」。**DMN へつなぐ前に 4 台を測る**: 台を足すほど伸びるのか、2 台で頭打ちかで、製品の作りが変わる（方舟の台ごとの記録を集める価値があるか）。台ごとに違う文の道は製品に既にある: 持ち主が「学習に使う」に同意した記録（E5、`ark rec learn <no> yes|no`、ark_rec.c）を `ark rec teach` が DMN の授業の輪へ入れる。隔たりは大きさ（§5）。

## 2. 腕（M、lr 5e-4、種 1・2、文は第 3・4 歩と同じ `/build/b6c/full6`）

- **shard4**: 4 台。台 r は先頭 6 MB の窓を `st_shard_start(r, 4, W)`（W=196,608）から順に 49,152 歩（各 1.5 MB）。K=1,536 歩ごとに 4 台の単純平均（`st_round_merge` を 4 台に、Adam やり直し、32 回）
- **same4**: 4 台とも窓 0 から（`-DB5S_NC_ZERO`）
- 比べる相手（写し、sha256 を判定に固定）: **shard2**＝第 4 歩の shard（`b6_fixtures/step4-pair`）、**alone**＝M-k の 1.5 MB、**full6**＝M-k の 6 MB（1 台・4 台分の歩数と文）
- 読みの点として各台 0.75 MB でも測る

## 3. 合否（測る前に固定）

- **DET-4**: 4 台の道具を 2 台で動かすと、`B6_SMOKE` の点で b6_pair_test の shard と全桁同じ
- **V1**: 2 種とも shard4 ≤ shard2 − 0.02（台を足すと伸びる。0.02 は第 4 歩の W2 と同じ線、種の幅 0.015 より上）
- **V2**: 2 種とも shard4 ≤ same4 − 0.02
- **NC**: same4 を shard4 として渡すと V2 赤。判定の自己試験: shard2 を shard4 として渡すと V1 赤、写しの sha が違うと赤、線ちょうど緑・0.0001 越え赤
- 読み: shard4 − full6（届いた割合）、gen_held、0.75 MB の点

## 4. 結果で次

- V1・V2 緑 → 台を足すほど伸びる。§5 の設計（同意した記録を MB で DMN の窓へ）
- V1 赤・V2 緑 → 2 台で頭打ち。合体の回数（K）か平均の作り（4 台の平均は 1 台あたりの寄与が 1/4）を先に
- V2 赤 → 4 台では別々の文が効かない。墓へ、2 台の作りのまま DMN へ
- DET-4 赤 → 判定しない

## 5. 製品との隔たり（次の設計の種、判断は要らない）

製品の DMN が学ぶのは授業の輪（CRADLE_RING_BYTES 6,144 B）だけ＝B6 の各台 1.5 MB の 250 分の 1。同意（E5）は記録ごとに既にあり、取り消すと輪と蔵（st_replay）から消える。4 台が緑なら、次は「同意した記録を MB の単位で DMN の窓に」（輪ではなく p-fs の上の窓、蔵の第 3 段と同じ置き場）の設計。

## 6. 作る回の手順と費用

1. 枝 `feat/b6-step5`。判定 `b6_quad_check.py` の自己試験を先に（判定なしで赤）
2. 道具は `b6_pair_test.c` に台の数 N（2 か 4）を足す（2 の行は今と全桁同じ＝DET-4）。student.c は変えない＝crown 不変
3. 容器で nice 19 の 4 本（shard4・same4 × 種 2）。1 本は第 4 歩の 2 倍＝約 20 時間（4 本同時）。CI の自己ホストと重ねない。走らせる前にディスクの空きを見る

変えないもの: b6_pair_check.py・第 2〜4 歩の写し・student.c・K・lr

## 7. 道具（12-12、feat/b6-step5、作りかけ）

`b6_pair_test` に mode shard2・shard4（`shardn`: 合体の前に全台の写しを取り、他の台を番号順に）。shard は第 4 歩のまま。煙（B6_SMOKE、容器）: shard2 の点の行は shard と全桁同じ（plain・nc_zero、種 1・2）＝DET-4 の前提。shard4・same4 も走る。**same4 は same（2 台）と全桁同じ**（煙の種 1・2: 全台が窓 0 から同じ値＝合体は何も変えない）＝cert で same4 の 2 腕を省き、第 4 歩の same の写しを V2 に使ってよい（おすすめ、費用は半分。煙で same4＝same を DET として確かめる）。残り: 判定 `b6_quad_check.py`（自己試験を先に）と `run_b6_quad.sh`、cert

**12-12 15:15 の回（作る回、監査待ち）**: 判定 `b6_quad_check.py`（自己試験 `b6_quad_selftest.py` を先に＝判定なしで Q1〜Q16 の 25 件が赤 → 判定ありで 25/25 PASS、CI [b6q-self]）と `run_b6_quad.sh`。決めたこと: V1 の線は据え置き、V1 の行に shard4−full6 を必ず並べる（注①）。cert は same4 を省き、V2 は第 4 歩の写しの same を読む＝**その種の DET-4 の same4＝same が緑のときだけ**（判定が強制、Q8b）。`B6_SAME4=1` で same4 の腕を足せる。DET-4 は run_b6_quad.sh の頭で B6_SMOKE の 8 本（det-shard・det-shard2・det-same・det-same4 × 種 1・2）、頭の mode と build も見る（写しの横流しを Q8c で赤）。煙（容器、B6_SMOKE・B6_SAME4=1、/build/b6q/smoke→pk-scratch/b6q/smoke）: **SMOKE PASS**、DET-4 は種 1・2 とも shard2＝shard・same4＝same（全桁）、4 腕 rc=0、shard4-1 の 0.75 MB 相当の点は 10:15 の回の煙と全桁同じ（4.4143）。**cert は 12-12 06:20Z に容器で開始**（shard4 × 種 1・2、B6_JOBS=2、nice 19、/build/b6q/cert.txt・/build/b6q/cert、台本の控え pk-scratch/b6q/cert.sh）

監査-280（12-12）注つき PASS（設計と道具、cert はまだ）: 道具の差分は shardn だけ（全台の写しを先に取る・他の台を番号順）。監査者が煙を取り直した（B6_SMOKE、種 1・2）: shard2＝shard、**same4＝same を直接比べて全桁一致**（実装者の煙の台本は same と same2 を比べていた＝§7 の主張は正しいが、比べていなかった）、shard4≠shard（比べに歯がある）。注: ① **V1 の線は種 1 で full6 より下**（shard2−0.02＝2.3464、full6＝2.3611）＝種 1 の V1 緑は「4 台が 1 台で 6 MB を 4 倍の歩数で学んだ所を 0.015 越える」こと。種 2 は線 2.3397 が full6 2.3236 より上。§4 の「V1 赤→2 台で頭打ち」は、shard4 が full6 に届いていれば頭打ちではなく「届いた」と読むこと（読みに shard4−full6 を必ず並べる）。線を変えるなら測る前に（作る回が決める）② same4 を省くなら DET として same4＝same を cert の煙で確かめる段を run_b6_quad.sh に入れる

監査-282（12-12）道具 FAIL: DET-4 が det のログの頭の seed を見ない＝種 1 の det を種 2 の名に写すと SMOKE PASS（V2 の種 2 が種 1 の証拠で第 4 歩の same を使えた）。**直し（12-12 18:55 の回、監査待ち）**: det_lines が頭の seed と starts（shard・shard2 は 0,W/2、same は 0,0、same4 は 0,0,0,0）も見る。自己試験に Q8e（det-*-2 が種 1 の写し）・Q8f（det-same4-1 が分割の starts）を足し、直す前の判定で 2 件とも赤 → 直して 27/27 PASS。実物の煙（pk-scratch/b6q/smoke/with-same4）は SMOKE PASS のまま、監査者の壊しの dir（pk-scratch/a282/b6brk）は直す前 SMOKE PASS → 直して RED (DET-4)。cert（/build/b6q）は直す前の判定の写しで走る＝CERT DONE の後、直した判定で取り直す

## 8. 結果（cert、2026-12-12 23:08 UTC、道具は feat/b6-step5 d715c162、判定は master 5d6da543 の b6_quad_check.py）

**緑（ALL PASS）**。ALL-ARMS・G1・COPY・DET-4（直した判定で 2 種とも shard2＝shard・same4＝same）・V1・V2・NC。ログ `tests/llm/b6_fixtures/step5-quad/`（腕 2 本・det 8 本・judge.txt。写しで判定し直しても ALL PASS）。sha256: shard4-1 8f6a9b6f…、shard4-2 45641c67…

| 種 | shard4 | shard2 | same4（写し） | alone | full6 | V1 −shard2 | V2 −same4 | shard4−full6 |
|---|---|---|---|---|---|---|---|---|
| 1 | 2.3164 | 2.3664 | 2.4801 | 2.4826 | 2.3611 | −0.0500 | −0.1637 | −0.0447 |
| 2 | 2.3194 | 2.3597 | 2.4953 | 2.4474 | 2.3236 | −0.0403 | −0.1759 | −0.0042 |

- 読み: 台を 2→4 に足すと −0.04〜−0.05 伸びた（V1、種の幅 0.015 より上）＝2 台で頭打ちではない。shard4−full6 は −0.045・−0.004＝4 台（各 1.5 MB）は 1 台が 6 MB を 4 倍の歩数で学んだ所に届いた。種 1 は越えたが種 2 は同じ＝**「1 台を越えた」とは言わない**（2 種で符号は揃うが大きさが揃わない）
- gen_held: shard4 2.1041・2.1081 対 full6 2.1231・2.0849（種 2 は full6 が良い）。0.75 MB の点 2.4159・2.4093
- 限界: 2 種だけ・K は 1 つ・4 台は同じ初期値から。same4 は走らせず第 4 歩の same の写し（DET-4 の same4＝same を根拠に）。det のログは直す前の道具で取ったもの（頭に seed と starts があり、直した判定が読めた）
- §4 により次は §5（同意した記録を MB で DMN の窓へ）＝第 6 歩の設計 `b6-step6.md`

監査-286（12-13）PASS: 容器 /build/b6q/cert の 10 本と写しの sha256 が全部一致。master 5d6da543 の b6_quad_check.py で写しから判定し直し、judge.txt と全行同じ（ALL PASS）。監査者の壊し: 種 1 の shard4 を種 2 の名に写すと ALL-ARMS・G1 で赤。「種の幅 0.015」は §2 で測る前に書いた値。
