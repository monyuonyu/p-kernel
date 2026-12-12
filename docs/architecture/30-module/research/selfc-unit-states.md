# 2-3 候補のコードの状態（設計 12-11、実装はまだ）

ROADMAP 2-3「候補・試用・有効・不良・引退。過去の版は消さず、今の版を別に指す」。2-2 の最初の切り分け（`selfc-perm-split.md`、feat/selfc-split）の上に作る。

## 1. 今の形（feat/selfc-split 4eddd024 と selfc_proc.c）

- 版は p-fs の `unit/<名>` の seq。消えない（2-3 の「消さない」は既にある）
- 「今の版」は adopt の表（名前・版・中身の id）＝**RAM だけ**、再起動で消える
- 不良は監督役の `bad[16]`（selfc_proc.c 315、試用期間 10 秒の中で死んだ版）＝RAM だけ、run は見ない
- **穴: 試用期間に死ぬと `sup_rollback`（517）が seq−1 を自動で起こす**＝adopt していない版・retire した版も動く。retire は動いている germ を止めない

## 2. 決めるもの（おすすめ）

1. 状態は 5 つ: 候補（save しただけ、既定）・試用（`selfc try <名> [<版>]`＝試用期間つきで 1 回動かす）・有効（adopt、名前ごとに 1 つ＝今の版）・不良（試用か有効の版が試用期間に死んだ、自動）・引退（retire、今の版を外す）
2. **不良の版は adopt を拒む**。adopt の前に試用を必須にはしない（最初の切りは小さく、陰性で歯を見せられる範囲）
3. **巻き戻しの戻り先は「前に有効だった版」**（seq−1 ではない）。無ければ止まるだけ（DEAD）
4. retire は動いている germ も止める
5. 状態の移り変わりは self/lin に 1 件ずつ（新しい種類 `LM_UNIT_EV_STATE` 9、uv＝版 | 状態<<10。名前は eng_digest に入れる）。**状態の正本は p-fs `ust/<名>`**（今の版・前に有効だった版・不良の版の一覧、1 ブロック）。PERM-MEMONLY に合わせ、永続の p-fs のときだけ書く（メモリだけの台は RAM のまま、注の行）

他の案: self/lin を歩いて状態を作り直す（名前が uv に入らず、256 件の窓もある）

## 3. 試験（試験先、master と feat/selfc-split で赤）`tests/host/run_selfc_states.sh`（libtcc）

- s1 死ぬ版（selfc test の crash の中身を save する口を足す）を try → 不良、adopt を拒む
- s2 有効 v1 → v2 を adopt して試用中に死ぬ → **v1 に戻る**（seq−1 の候補の版ではない。間に候補を 1 つ挟む）
- s3 retire で動いている germ が止まる（reap の行）
- s4 PKERNEL_PFS_DIR で再起動しても今の版と不良が残る
- s5 self/lin に状態の記録（try・adopt・bad・retire の 4 件）
- 陰性: `-DSELFC_NC_SEQ_ROLLBACK`（seq−1 に戻る）で s2 赤、`-DSELFC_NC_FORGET`（ust を書かない）で s4 赤

## 4. 変えないもの

germ の囲い・試用期間の長さ・署名・仲間の道・crown（selfc はホストだけ）

## 5. 順番

feat/selfc-split の監査 PASS と合流の後に枝 `feat/selfc-states`。s2 の穴が一番重い＝先に

## 6. 実装（12-12、feat/selfc-states、監査待ち）

- `selfc try <名> [<版>]`・`selfc hist`・`selfc save <名> crash|long`（試験用の固定の中身）。状態の表は selfc.c（`ust_*`）、記録は `ust/<node 2 桁>/<名>`（名前は 9 文字まで、越えたら保存しないと表示）。self/lin は `lm_self_append_unit_state`（hosted だけ、eng_digest に名前）
- 監督役は `selfc_state_note_bad` と `selfc_state_rollback_target` を呼ぶ。戻り先は「有効の版（死んだのが試用なら）→ 前に有効だった版 → 無ければ DEAD」。**cert の名前（selfc_local、`selfc test` の gate）だけ従来の seq−1**（cert を変えないため）
- 決めたこと: run も不良の版を拒む（帯。陰性で「不良の版を adopt したまま run が動く」形が見えた）。retire は前の有効の版を prev に残す。try は retire の名前にも効く（操作者の明示の動き、adopt と同じ）
- 試験先 fb1229d9 で s1〜s5 全部赤 → 枝で ALL PASS。陰性 SEQ_ROLLBACK で s2 赤（連鎖で s4・s5 も赤）、FORGET で s4 赤（s5 も赤）。crown 不変
- s6（監査-275 注②）: 2 台と relay。node 1 の記録（ust/00/u、PKERNEL_NODE_ID=1 は drpc の 0）と unit/u が node 2 に届いてから、node 2 の run は拒む。陰性 SHARED_UST（全台が ust/01/）で s6 だけ赤。s6 は master でも緑（何も残さないので混ざらない）＝歯は陰性だけ
- 限界: ① ust の名前の node は下 8 ビット（256 台を越えると重なる）② 状態の表は shell と監督役の 2 つのタスクから触る（短い書き込み、錠なし）③ 不良の一覧は 8 つまで ④ 候補の状態は記録しない（unit/ の seq がそれ）

監査-275（12-11）注つき PASS（事実の 315・517 行・種類 9 の空きはコードと一致）。作る回へ: ① uv は 20 ビット＝版は 10 ビットで 1023 まで、越えたら記録しない（黙って切らない）② `ust/<名>` は pfs_repl で仲間へ複製され、新しい seq が勝つ（台帳 SELF-REF-REGION-SHARED と同じ形）＝名前に node id を入れる（`ust/<node>/<名>`）か複製から外す。2 台で混ざらない試験を s4 に足す

監査-280（12-12）限界つき PASS: 容器で試験先 fb1229d9 は s1〜s5 赤（s2 の赤は crash の保存が無いため。seq−1 の歯は陰性 SEQ_ROLLBACK＝4->3）、合わせた木で ALL PASS 2/2（s6 込み）、陰性 3 つは狙いの s が赤、split・save-run ALL PASS。監査者の壊し 4 つ: m2（読み戻しで adopt の表を戻さない）は s4 赤／m3（不良の prev へ戻る）と m5（retire を保存しない＝再起動で引退した w が再び動く）は s1〜s6 が緑 → 監査で c1・c2（3 回目の起動）を試験に足し、m3 は c2・m5 は c1 で赤、直しの木で緑／m6（run の帯を外す）は緑＝帯は今の道では冗長（adopt した版が不良になると戻り先が必ず active を替える）。perm.c の selfc.c の 5 行は d3ddfeab の 3 行で drift（CI は警告で緑）→ 監査で番号を直した。限界: 表の満杯（16 名）で状態が効かなくなる・試用が死ぬと有効の版が起こされる（設計どおり、試験は c2 で見る）
