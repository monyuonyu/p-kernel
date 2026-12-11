# 2-2 書く・作る・読み込む・有効にする・引退・巻き戻しを別の権限に（設計 12-11、最初の切り分け）

ROADMAP 2-2「コードを書けると動かせるを同じにしない」。2-1 の表（`perm`、perm-stage.md）では L5（書く）と L6（配る）がどちらも `selfc` の道。

## 1. 今の形（arch/linux/selfc.c、master edcdfd35）

| 動詞 | 実際に起きること |
|---|---|
| `selfc save <名>` | p-fs の `unit/<名>` に保存（書く）＋ `selfc_note_local` で**その名前を動かせる印**（1151 行）＋ `selfc_sign_unit` で自分の鍵の署名を `unitsig/<名>` に出す（1158 行）＝**鍵を adopt した仲間はそのまま動かせる** |
| `selfc run <名>` | 名前が印つき、または署名が adopt した鍵 → `selfc_germ_launch` で作る（libtcc）・読み込む・有効にする（germ を起こす）を一度に。動くのは**いつも頭の版**（selfc_head_seq） |
| `selfc adopt <名>` | 名前だけの印。**版にも中身にも縛られない**＝後で同じ名前に別の中身を保存しても動く |
| 引退・巻き戻し | 口が無い |

つまり 1 回の `save` で L5（書く）・L6（自分で動かせる）・L6（仲間が動かせる）が同時に起きる。

## 2. 最初の切り分け（おすすめ）

1. **書くと動かせるを分ける**: `save` は書くだけ。`selfc_note_local` を呼ばない
2. **有効にするは版に縛る**: `selfc adopt <名>` は「今の頭の版の番号と中身の id」を記録する。`run` はその版を作って動かす（頭ではない）。新しい版を保存しても、もう一度 adopt するまで前の版のまま
3. **配るを分ける**: `save` は署名しない。`selfc sign <名>` を新しい動詞にして、adopt 済みの版だけに署名する（自分で有効にしていないものを仲間に配らない）
4. **引退と巻き戻し**: `selfc retire <名>`（印を外し、引退の表に入れる。run は署名の道も含めて拒む＝再び adopt するまで。監査-275 A1）、`selfc adopt <名> <版>`（前の版に戻す＝巻き戻し）
5. 記録: adopt・sign・retire のたびに self/lin に 1 件（perm の記録と同じ道。PERM-MEMONLY に合わせて永続の p-fs のときだけ）

他の案: 環境変数で切り替え＝既定が今のままで効かない。人の鍵での adopt＝2-8 の仕事

## 3. 試験（試験先、master で赤）`tests/host/run_selfc_split.sh`（libtcc が要る。無ければ SKIP）

- q1 `save` の後の `run` は拒む（master では動く＝赤）
- q2 `adopt` の後の `run` は動く。動いた版の番号が adopt した版
- q3 新しい版を `save` → `run` は前の版のまま（master は頭＝赤）
- q4 `save` だけでは `unitsig/<名>` が無い。`sign` の後にある（master は save で出る＝赤）
- q5 `retire` の後の `run` は拒む。q6 `adopt <名> 1` で版 1 に戻る
- q8 自分の鍵を adopt した台で sign→retire→run は拒む（陰性 SELFC_NC_RETIRE_SIGNED で赤）
- 陰性: `-DSELFC_NC_SAVE_RUNS`（save が印をつける）で q1 赤、`-DSELFC_NC_HEAD`（run が頭）で q3 赤

## 4. 直す既存の試験

`run_selfc_save_run.sh` と CI の「selfc save -> run, and the code over gossip」は手順に `adopt`・`sign` を足す（期待の文は変えない）。`run_mind_snapshot.sh`（save だけ）と selfc の内部の試験（657・710・958 行は試験の中で印をつける）はそのまま

## 5. 変えないもの

germ の囲い（crash の境）・署名の形式（SIGN_MANIFEST）・`selfc adopt key`・genome sprout（署名なしの道は 2-8 の仕事。perm の表の行のまま）・crown（selfc.c はホストだけ）

## 6. 限界

adopt の印は RAM だけ（再起動で消える）。永続は 2-3 で決める。持ち主の動詞だけで、仲間・web の道は増やさない

## 監査-274 の注（2026-12-11）

事実（1151・1158 行、run は頭の版、adopt は名前だけ、引退の口なし）は selfc.c と一致。注: 仲間の道（`selfc_signed_accept`）は**頭の版**の中身で署名を確かめる。save が署名しなくなると、作者が新しい版を保存しただけで仲間は前の署名の版も動かさなくなり（安全側に倒れる）、巻き戻した版への `sign` も仲間では通らない。実装では、仲間が署名の書く版（`artifact_ver`）を動かすか、頭だけを認めるかを決めて q に足す。adopt の印が RAM だけなのは今の local・adopted の表と同じで良い。

## 7. 実装（12-11、feat/selfc-split）

§2 の 1〜4（5 の記録はまだ）。run の前に adopt した版の id を確かめる。監査の注への答え: 仲間は頭の版のまま（安全側）。試験 `run_selfc_split.sh`

## 監査-276 の注（2026-12-12、限界つき PASS）

使い捨て容器で q1〜q8 を取り直し、実装者の数字と同じ（試験先 56c57138 は q8 だけ赤、枝 2/2 ALL PASS、陰性 3 つは狙いの q だけ赤）。監査者の攻め（自分の鍵を adopt した台で retire の後に鍵を adopt し直す・無い版 9 を adopt・新しい版を保存・引退の表を満杯にする）は枝で全部拒み、陰性 SELFC_NC_RETIRE_SIGNED では 3 つとも動いた。限界: ① SELFC_ISOLATE=0 の道は retire も adopt も見ない（表の L6 の行のとおり、前から）② 監督役の巻き戻し（seq−1）は retire を見ない＝2-3 ③ 署名は中身の id だけを縛るので、同じ中身の新しい版も前の署名で通る ④ CI の段は UMP x86_64 に約 8 分足す（作業キュー SPLIT-CI-JOB）
