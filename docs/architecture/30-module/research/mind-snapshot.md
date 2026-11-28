# 1-5 心のスナップショット（PR-1、設計と合否）

2026-11-27 00:30 の回。コードはまだ無い。合否は実装の前に固定。試験 tests/host/run_mind_snapshot.sh。

## 1. 今あるもの（コードで確かめた）
- genome/manifest は部品を**名前**で指す＝中身が変わっても同じ記録で、版を固定できない
- self/lin は版を持つが、指すのは dtr/weights・engram の要約・ark-profile だけ
- r3 の重みは p-fs でなく mind.rw。知識（r3_fq と出どころの表）は RAM だけ

## 2. 形
記録 MIND_SNAP v1（固定幅・packed・_Static_assert、376 B＝1 塊。設計の回は 416 B と書いたが 16＋9×40 の計算違い、11-29 の実装で直した）＝見出し 16 B ＋ 枠 9 個×40 B。枠は {kind, state, seq, id[32]}。state は head（p-fs の頭の manifest id）／digest（RAM の中身の sha256、取り戻せない）／absent／unreadable。
枠の順: code（unit/* の頭を名前順に並べた要約）・dtr（dtr/weights の頭）・r3（動いている rw[] の sha256、seq＝merge_epoch）・facts（今の信念を鍵順に並べた要約、seq＝件数）・engrams（lm/engrams）・lineage（self/lin の、スナップショットの記録ではない一番新しい頭）・floor（law/floor）・stop（止まりの状態と鍵の表の要約）・human（self/prof）。
**時刻は入れない**（同じ状態＝同じ id）。名前 "self/snap" に保存（self/ は node に留まる＝SELF-REF の直し）、self/lin に種類 7（eng_digest＝記録の id）を 1 行足す（鎖は増やさない）。前と同じ id なら何もしない。hosted だけ（新しい .c は両ホストの Makefile と Android CMake へ。ベアの .text は変えない）。

シェル: `mind snapshot`（撮る）・`mind snapshot show`（読むだけ）。出力の形は試験が読むので固定: `[snap] took|unchanged seq=<n> id=<64桁>`、各枠 `[snap]   <名前> <state> seq=<n> id=<64桁>`、`[snap] linked self/lin seq=<n>`、show は `[snap] show seq=<n> id=<64桁>` と `[snap] link ok`、読めなければ `[snap] show: unreadable`。

## 3. 合否（master では全部赤）
- S1 冪等: 続けて撮ると 2 回目は unchanged・同じ id
- S5 読むだけ: show 3 回の後も unchanged
- S2 感度: teach→facts、stop key→stop、selfc save→code、眠りの保存→r3 が変わる。各腕で code・floor・stop・human のうち狙い以外は同じ
- S3 系譜: 最後の linked の seq＝pfs log self/lin の頭、show で link ok
- S4 死を越える: kill -9 の後、show が最後の id を返す。撮り直すと code・dtr・engrams・floor・stop・human は同じ、r3 は復元の行があれば同じ。**facts は記録だけ**（RAM なので変わりうる＝所見）
- S6 改ざん: 記録を壊すと show は unreadable

（11-29 の実装で試験に 1 行: T1 の前に `selfc save snapt.c` を 1 回。`selfc save` は毎回同じ見本のソースを保存するので、最初の保存は名前を足し、名前だけの要約（NC1）でも変わってしまう。2 回目＝同じ名前の新しい版にして、NC1 が効くようにした。線は変えていない）
陰性（-D、狙いの項目が赤になること）: NC1 `MSNAP_NC_BYNAME`（名前の要約＝genome の形）→ S2 code 赤、NC2 `MSNAP_NC_NOFACTS` → S2 facts 赤、NC3 `MSNAP_NC_NOLINK` → S3 赤、NC4 `MSNAP_NC_SELFLIN`（lineage に自分の記録も数える）→ S1 赤。

## 4. 限界（先に書く）
- カーネルの像の id と student（B5）の重みは v1 に入れない。code は selfc の部品だけ
- digest の枠は「違う」と分かるだけで戻れない（2-4 の巻き戻しは head の枠だけ）
- 名前の表は 16 枠。満杯なら失敗と 1 行で言う（使用数は実装の回で測る）
