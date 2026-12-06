# 軌道 B: 過去の授業を混ぜて学ぶ（replay の蔵。11-29 設計、11-30 実装・判定 PASS）

## 1. 何が効くのか

- 授業の輪は 1 つ（CRADLE_RING_BYTES 6 KB）で次の授業が上書きする。脳は最新の 6 KB を何百周も学ぶ。繰り返しの値打ちは 16 周ほどで尽きる（Muennighoff ほか arXiv:2305.16264、R*≈15）
- CLEAR（arXiv:1811.11682）: 過去を貯水池で一様に残し新しい物と 50:50。小さな蔵でもほぼ無限の蔵並み。Ibrahim ほか（2403.08763）は 5〜25%

## 2. 探り（見た種 403・404、容器 /build/b5r、台本 pk-scratch/b5r）

- 先に候補②（1 台の Adam のやり直し・Lookahead）: lr 1e-3 の 1,536 歩で −0.04〜+0.03 と符号が揺れ、6 KB で 6,144 歩ではやり直し 3.398→3.907・Lookahead 4.152（過学習）。妨げはデータの量と読んで題材を替えた
- replay（授業 8 つ×1,536 歩、ST_LR）: f 0.5 で ring より 過去の授業の held −0.471・−0.442、今の授業 −0.543・−0.420、一般 −0.419・−0.481。f 0.25 は 6〜8 割の得（probe4）。陰性 nc の腕は 3 つとも ring と 4 桁同じ
- **foreign（過去の授業でない同じ量の文）も同じだけ効く**: rp − foreign は過去の held で −0.024・−0.011。効きの正体は「見る文の量」で、忘れ止めではない（8 授業が 1 つの文から）。だから「その授業だから」の門（R3）は判定の前に外し、読みに回した
- **ずれのある舞台（probe5、種 403〜406、前半 4 授業 B3・後半 4 授業 C のソース）では違う**: ring は前半の held 5.45〜6.42 まで忘れ、rp 3.28〜3.59、foreign（C を蔵に）4.59〜5.35。rp の今の授業は ring より良く（全種）、foreign より悪い種がある（403: 3.760 対 2.418）。方舟の記録は話題がばらばら＝次の段

## 3. 入れる所

- `st_replay`（student.h/.c、hosted）: 最大 ST_REPLAY_MAX 16 授業 × ST_REPLAY_BYTES 6 KB。`st_replay_init(r, seed)`・`st_replay_add(r, bytes, len, tag)`（写す。満ちたら貯水池）・`st_replay_drop(r, tag)`・`st_replay_window(r, seqlen)`（残した授業を一様に選び train の 3/4 の窓だけ）。試験は `n`・`buf`・`len`・`tag`・`seen` を読む
- 呼び手（P を満たしたら第 2 段）: 輪に新しい授業が入る時に前の授業を蔵へ、DMN の窓を確率 f で蔵から。**`ark rec learn` を取り消したらその記録を蔵からも消す**（決まり 11）。授業の来ない端末では変わらない。p-fs は第 3 段
- 陰性 `-DSTRP_NC_NONE`（蔵が窓を出さない＝今の製品）

## 4. 合否（判定の種 431〜438、run_st_replay.sh、線は見た種の後・判定の前に固定）

腕 ring（今）・rp（f 0.5）・foreign（読み）。

- **Z1〜Z9**（unit）: 空・引数・train の窓だけ・全部選ばれる・drop・写し・貯水池・決定的・短い授業。写し（製品でない）の壊し FIFO→Z7・held の窓→Z3・drop しない→Z5 だけ赤
- **R1**: rp.old ≤ ring.old − 0.20 が 6/8 以上
- **R2**: rp.cur ≤ ring.cur + 0.05 が 6/8 以上
- **R4**: rp.gen ≤ ring.gen + 0.02 が 6/8 以上
- **NC**: nc で unit 赤・R1 赤
- **P**: R1・R2・R4 PASS。満たさなければ道具のまま

判定（11-30、種 431〜438）: R1・R2・R4 とも 8/8、NC で R1 0/8＝P。ただし rp−foreign は 8 種とも 0 以上（効くのは量のまま）。言えるのは 1 台・S・B3 の文の上だけ。

## 5. 第 2 段＝呼び手（11-30 22:00 の回、枝 feat/st-replay-callers。試験先、実装は次）

効くのは量であって忘れ止めとは言えない（§2）。だから第 2 段で言うのは「蔵が製品の道に載り、同意を守る」ことだけで、賢さの主張はしない。
- 蔵は student_shell.c が 1 つ持つ（hosted と Android だけ。ベアメタルは cradle も student_shell も無い＝crown は動かない）。cradle_lesson_ingest が輪を書き換える直前に、前の授業（live の長さ以上）を弱い口 student_replay_offer で蔵へ。凍結中は今までどおり延ばす＝バッチの途中で蔵は変わらない
- DMN の歩 i は (バッチの番号, i) の hash で f=0.5 を決め、当たれば st_replay_window から。蔵が空なら乱数を引かない＝今の製品とバイト単位で同じ。切れ目で分けても同じ列（蔵の乱数はバッチの中で他に使わない）。人の `student` の道は変えない
- 同意: `ark rec teach` の授業は tag の上の bit で ark 由来と印す。`ark rec learn <no> no` は、輪の照合より前に、ark 由来の授業を蔵から全部消す（その記録が入っていたかは見ない＝消しすぎる側、次の teach で戻る）。バッチの途中で 1 つでも消えたらバッチを捨てる（消した授業の窓をもう 1 歩も学ばない）
- 限界: 蔵は RAM だけ（再起動で空＝p-fs は第 3 段）。網からの授業は ark の取り消しで消えない（その人の記録ではない）。休み（g_dmn_rest）は蔵では起きない

合否（試験 tests/host/run_st_replay_live.sh、master で赤）:
- **C1**: teach A → `cradle probe` の `[cradle-replay] n=0`、teach B → n=1 seen=1 ark=1
- **C2**: `learn 1 no` → n=0 と「[ark-rec] learn: the replay store dropped 1」
- **C3**: `student replaytest`（自己検査）: 蔵が空なら DMN の窓は window() と全バイト同じ／蔵に 1 つで 1 バッチの 35〜65% が蔵から、全部その授業の train の部分／8 歩ずつと一度とで窓の列が同じ／バッチ中の drop でバッチが止まる
- 陰性: -DSTRP_NC_NONE→C3 だけ赤、-DSTRP_NC_NO_ADD→C1、-DSTRP_NC_NO_DROP→C2、-DSTRP_NC_KEEP_BATCH→C3 だけ赤。既存の run_ark_e5 は ALL PASS のまま

## 6. 話題が変わる授業での判定（12-06、枝 test/b-replay-shift。線は走らせる前に固定）

問い: 蔵は「忘れ止め」か、ただ「見る文が増える」だけか。CLEAR（Rolnick ほか 2019、本文 §4）は 50:50・貯水池で、比べたのは「蔵なし」と「別々に学ぶ／同時に学ぶ」だけ＝**同じ量の別の文の対照は無い**。ここをこちらで足す。
- 授業 0〜3 は B3 の文（前半から）、4〜7 は C のソース（前半から）。腕 ring・rp（前の授業を蔵へ、f 0.5）・foreign（同じ回数・同じ量を C の後半から蔵へ＝新しい話題の別の文）。蔵は製品の st_replay そのもの。製品のコードは変えない（だから「master で赤」の試験先は無く、陰性 -DSTRP_NC_NONE が赤の役）
- 試験: tests/llm/run_st_replay_shift.sh（student_replay_shift.c、判定 st_replay_shift_check.py）。文 A sha256 cd547442…、文 B f58055ab…（pk-scratch/b5r/textb.txt）
- 判定の種 461〜468（見た種 403〜406 の probe5 とは別、probe5 は foreign の切り出しが授業と重なりうる所があったので切り出しを分け直した）。各 6/8 以上:
  - **S1** rp.oldA ≤ ring.oldA − 1.00（見た差 −2.02〜−3.14）
  - **S2** rp.oldA ≤ foreign.oldA − 0.50（見た差 −1.26〜−1.76）＝量ではなく過去の授業だから
  - **S3** rp.cur ≤ ring.cur + 0.10、**S4** rp.gen ≤ ring.gen + 0.02
  - **NC** 陰性のビルドの rp で S1・S2 とも赤。読むだけ: rp.cur − foreign.cur（probe5 の 403 は +1.34）
- PASS なら蔵を p-fs に置く第 3 段の設計へ。FAIL なら墓の表に書いて締める（線は動かさない）

**判定（12-06 13:05〜13:49、容器 /build/b5rs、実装者が走らせた＝監査で取り直す）: PASS。** S1・S2・S3・S4 とも 8/8、NC で S1・S2 とも 0/8（陰性の値は輪と 4 桁同じ、蔵から引いた歩 0）。ring.oldA 5.18〜6.05 → rp 3.26〜3.47、foreign 4.10〜5.05。**rp − foreign（oldA）−0.77〜−1.74**＝同じ量の新しい話題の文では前の話題を保てない＝ここでは「量」でなく「過去の授業」が効いた。読むだけ: rp.cur − foreign.cur は −0.01〜+0.52（新しい授業では別の文の方が良い種が多い＝蔵の代償）。
限界: 1 台・S・文は 2 種（B3 と C）で話題の切り替えは 1 回、授業 8 つ＝蔵は 7 つ全部を持つ（貯水池の捨てる側は通らない）、f 0.5 だけ、「前の話題の別の文」の腕は無い（この授業だからか、前の話題だからかは分けていない）。

**監査-257（12-06 17:00 の回）: 限界つき PASS。** 種 461・465 を取り直して 4 腕・NC とも 4 桁一致（決定的）。切り出しは重ならない（例 461: B の授業 24576〜49152、foreign 198786〜）。**監査者の腕 olda**（rp と同じ足し方で、A の後半＝授業に無い前の話題の文を蔵へ。pk-scratch/au257/olda.py）: oldA は 461・462・465・468 で 3.05・3.20・3.14・3.32＝**rp（3.30・3.27・3.31・3.47）より 4/4 良い**。＝効いているのは「前の話題の文が混ざること」で、「過去の授業そのもの」ではない。S2 の注「量ではなく過去の授業だから」は「新しい話題の文の量ではなく、前の話題の文だから」に読み替える。製品では蔵の中身＝過去の授業が手元にある前の話題の文のすべてなので、§7 の判断は変わらない。olda は B の授業の後も A だけを足す（oldB・cur は rp より悪い＝そろった対照ではない、読むだけ）。
## 7. 第 3 段＝蔵が再起動で消えない（12-06 設計、枝 feat/st-replay-persist。試験先、実装は次の回）

§6 で忘れ止めとして効くと分かった。だが蔵は RAM だけ＝再起動で空になり、話題が変わった後に再起動した台は前の話題を取り戻せない。
- 置き場: 重みと同じ `pfs_dur_write`（PKERNEL_PFS_DIR、temp＋rename＋fsync）、別のファイル `ns1_replay.bin`。書くのは蔵が変わった時（offer で入った・drop で出た）だけ＝授業が来る間隔。持続が OFF なら今と同じ
- **ark 由来の授業（tag の上の bit）はディスクに書かない。** 人の記録の原文を平文でノードに残さないため、また取り消しで RAM から消した後にディスクの写しが残る道を作らないため。ark の授業は次の teach で戻る（今と同じ）。暗号にして置くのは鍵の仕組みと一緒に後の段
- 形: 頭（印・版・n・seen・rng）＋授業ごとの len・tag・中身＋全体の検算。読むのは蔵を最初に使う時。印・版・長さ・検算のどれかが合わなければ「[cradle-replay] persisted store rejected」で空の蔵（落ちない）
- 試験 tests/host/run_st_replay_persist.sh（master で赤＝`student replayseed` が無い）: P1 再起動で網の授業 2 つが戻り ark は 0、P2 PFS の置き場のどのファイルにも ark の中身が無い、P3 1 バイト壊したファイルで n=0・拒んだ印・最後まで走る。陰性 -DSTRP_NC_NOPERSIST→P1、-DSTRP_NC_PERSIST_ARK→P2、-DSTRP_NC_NOCHECK→P3
- `student replayseed` は試験の口（作った授業を入れるだけ、網・ark の道は通らない）。限界: 本物の網の授業と取り消しの後の再起動は、この試験では通らない

**監査-257・258（12-06 17:00・18:45 の回）: 限界つき PASS。** 枝の木と master bb9a0fab に合わせた木の両方で run_st_replay_persist.sh ALL PASS（陰性 3 つ赤。NOPERSIST は P1〜P3 とも赤＝ファイルが無いので当然）、run_st_replay_live.sh ALL PASS（陰性 6 つ赤）。監査者の壊し: 起動時に読まない→P1・P3 赤、ark の印を bit 30 で見る→P1・P2 赤。自己試験は本物の蔵を退避・復元し、ディスクに触れない（replay_drop_ark_mem）。限界: ① strp_save は g_replay_blob を PK_NOSW の外で書き出し、一時ファイルの名前も 1 つ＝offer（cradle）と取り消し（ark_rec）が重なると混ざりうる。像に ark の授業は入らない＝漏れない、混ざったファイルは FNV で弾かれ空の蔵＝失う側（未測定、まれ）② strp_load は PK_NOSW の中でファイルを読む ③ `student replayseed` は製品のシェルにある＝打つと作った授業 2 つがディスクに残る（試験の口、§5 の replaytest と違い本物の蔵に入る）

**③ は閉じた（RSH2＝fix/replayseed-hook、監査-260 で PASS）**: `student replayseed` は -DSTRP_TEST_HOOK のビルドだけ。試験 P0（フックなしのビルドで印なし・ファイルに NETLESSON なし・n=0）は直す前に赤・直した後に緑。監査者の壊し（#ifdef の名を違える）で P0 緑・素の P1〜P3 赤＝試験は本当にフラグに頼る。限界: 出荷のビルドで打つと、知らない副コマンドと同じく後ろの道（赤ちゃんを作り蒸留して保存）へ落ちる＝前からの振る舞い
