# DMN-NETSTALL: 赤子の蒸留が hosted の net_task を止める（直しの設計）
<!-- vmodel rung: PARTIAL -->
<!-- vmodel certs: `run_dmn_netstall.sh` `run_dns_e1.sh` -->

2026-12-11 22:00 の回。台帳の行 DMN-NETSTALL の直しの設計。試験先は `tests/host/run_dmn_netstall.sh`（[dmn-netstall]）。

## 1. 何が起きているか（読みと測定）

- hosted は SIGALRM で本当に横取りする（`arch/linux/x86_64/preempt.c` maybe_preempt）。例外は 3 つ: PK_NOSW の区間の中・pool の仕事中・libc の中。
- `ST_TRAIN_STEP`（student.h）は 1 パス（zero_grad・forward・backward・adam）を**まるごと 1 つの PK_NOSW の区間**で包む。st_forward・st_backward も関数ごとの区間。22 MB の赤子では 1 パス約 120〜300 ms、その間 net_task は poll できない。
- だから K（ST_DMN_PASS_BUDGET）を減らしても gap の**数**が減るだけで**大きさ**は変わらない（12-11 19:05 の回の PASS_BUDGET=1: 1 つ 190〜240 ms）。
- 試験先（容器 /build/dns、98e67911＋試験）: そのままの木で 100 ms 超えの gap 49 回・パス 40 回＝ほぼ 1 パスに 1 回。

## 2. 直し（おすすめ）: パスの中で「息継ぎ」し、割り込まれたらそのパスを捨てる

1. **息継ぎ**: `pk_nosw_breathe()`（hosted の preempt.c だけ）＝今の task の NOSW の深さを一度 0 にして溜まった切り替えを行い、深さを戻す。st_forward・st_backward の**層の境目**で、`m->breathe` が立っているときだけ呼ぶ。立てるのは DMN のパス（sleep_rounds_resume）だけ。
2. **割り込みの検出**: 2 つの数を持つ。`st_cache_epoch`（cache_get のたびに +1。**cache_get は置き場を free して確保し直す**＝息継ぎの間に別の forward が走ると、こちらの c は解放済み）と `st_breathe_gen`（student_consol_abort で +1＝書き手が来た）。**息継ぎの直後に**どちらかが動いていたら、その場で forward/backward から抜ける（解放済みの置き場に触らない）。DMN はそのパスを捨てる（grad を 0 に、adam をしない、カーソルを進めない＝同じ番号をやり直す）。捨てた数は `cradle probe-canon` の後ろの 1 行に出す。
3. adam は息継ぎしない（今どおり 1 つの区間）。

**決定性**: 割り込みが無ければ演算の順も値も同じ＝バイト同一（cooperative-yield-plan §2.2 の約束と同じ形）。読むだけの割り込み（chat の kv_step）は w を変えないので、やり直したパスは同じ値になる。書く割り込みは今どおり abort するので、バッチは新しく始まる。

他の案と、選ばなかった理由:
- K を 1 に・毎拍呼ぶ: gap の大きさが変わらない（§1）。
- 影のモデルで学んで最後に入れ替える: メモリが倍（22 MB＋Adam の 2 倍）、電話の台で無理。
- 区間を外すだけ: 他の task の forward が置き場を上書きし、壊れた grad で adam が走る（検出が要る）。

## 3. 試験

- [dmn-netstall] g1（IDLE の後の 100 ms 超え ≤ 1）・g2（最長 ≤ tau 250）・g3（パス ≥ 4）。試験先の木で g1・g2 赤、`-DST_DMN_INTERVAL=1` で g3 赤（空の緑を捕まえる）。
- 直しの陰性: `-DDNS_NC_NO_BREATHE`（息継ぎしない）で g1 赤。**DNS-NC-TEETH（12-13）**: 息継ぎの無い 1 パスは GitHub のランナーで 105〜174 ms（CI 48982196154）、速いランナーでは 100 ms 未満（CI 49006102364: 陰性が gap 0 で緑＝段が赤、promote 07f5c7df が止まった）。trace の線を `PKERNEL_WRTT_GAP_MS`（10〜1000、既定 100）にし、CI の陰性の腕だけ `NS_GAP_MS=50`。素の腕は 100 のまま（容器では素の腕の最長は 56 ms＝50 にすると赤）。容器の確かめ: 線 10 で枝 2,404 回・master 0 回（env を読まない）・線 5（範囲外）0 回。限界: ランナーがさらに 2 倍速いと 50 でも歯が消える。**監査-285**: 監査者の壊し＝素のカーネルを線 50 で（load 3〜5、2 腕×2 回）gap 0＝緑、同時の陰性＋線 50 は 39〜40 回で赤＝50 は素の雑音より上（12-13 03:05 の回の「容器では素の最長 56 ms」は混んだ容器の線 10 の測り）
- 割り込みの腕 `NS_POKE=1`（p1）: 蒸留の間に `cradle probe` を 4 秒ごと。捨てたパスの数（dropped=）を出し、最後まで生きていることを見る。**捨てない陰性（解放済みの置き場に書く）は作っていない**＝検出の歯は試験で示していない（限界）。
- 既存: [yield] のバイト同一・[st-replay]・stop-student・cradle の試験が緑のまま。

## 4. 変えないもの・限界

- ベアは student.c を作らない＝息継ぎの関数は hosted の preempt.c だけ。crown は測って同じことを示す。
- aarch64 hosted（arch/linux/aarch64/preempt.c）にも同じ関数を足す。
- 1 層の中の最長の区間（約 30〜60 ms の見込み）は残る。遅い機体で足りるかは測る。

## 5. 結果（12-11 22:00 の回、実装者の測定）

容器 /build/dns3（5ebe704f）: 直し 2/2 ALL PASS（100 ms 超え 1・0 回、最長 131 ms、40 パス）、陰性 NO_BREATHE は g1 赤（40 回、最長 265）、p1 は 27 パス・捨てた 1・最後まで生存。40 パスの canon_probe は直し 2 回・陰性・直す前の木とも 2.9536（4 桁の一致まで）。[yield] rc=0（ただしネイティブのビルドで息継ぎの道を通らない）。aarch64 ホスト版のビルド OK・警告 57。別の発見: `cradle probe` 自体が 1.4〜1.9 秒 net_task を止める（評価がまるごと 1 区間）。

## 6. 監査-281 の注（12-12、限界つき PASS）

- 再現（容器 /build/a281、2 腕ずつ同時）: 試験先 70290bff g1 赤 40 回 ×2、合わせた木 audit/a281 ALL PASS（1 回・0 回）、NO_BREATHE g1 赤 40 回で g3 緑、p1 ALL PASS（29 パス・捨てた 1）。crown aarch64 edf54505・x86 902d7460 不変。
- **混んだ群れでは足りない**: rowfull N3RF_PFS=1（6 台、別の 6 台と同時＝4 CPU に 12 台）で、直しの木も IDLE の後の 100 ms 超えが 1 台 20〜30 回（同時の plain 16〜24 回）。減ったのは 500 ms 超えだけ（31→6）。層 1 つ（と adam）の区間が混んだ CPU では 100〜500 ms になる＝§4 の「遅い機体」がここで見えた。台帳の行は閉じない。混み具合を下げると効く: 直し＋蒸留なしの 6 台を同時（直す前の同じ組は 1 台 8〜16 回）で 1 台 2〜5 回、直しの 6 台だけで 5〜9 回（どれも ALL PASS）。0 にはならない。
- 監査者の壊し m1（backward で息継ぎしない）: g1 赤 10 回（最長 141 ms）、同時の対照 0 回＝試験は半分の直しを見分ける。build_all ALL OK（5587fbac）。
- 検出（epoch・gen）の歯は 3 回取っても見えない（DNS-E1）: ASan では起動が遅く、突きと息継ぎが重ならなかった（捨てた 0）。UBSan は既存の swim.c の IP4 の int シフトで起動直後に止まる。決まった所で割り込む試験用の動詞が要る。
- 読み: DMN は優先度 13（student_region_task と同じ、同じ優先度は息継ぎで譲らない）。息継ぎで走るのは上の優先度の task だけで、g_student の書き手は abort（gen）か forward（epoch）を通る。abort と重なって捨てたときカーソルは i に戻るが、次の呼び出しで新しいバッチが 0 から始まる＝害なし。

## 7. DNS-E1: 検出の歯（12-12 15:15 の回、実装者。監査-282 PASS: 試験先 49679a95 の nc は NC FAIL・合わせた木 ALL PASS 2/2・nc は epoch 2 腕 UAF と gen 2 腕 FAIL・監査者の壊し 3 つ（gen を見ない／forward が判定を無視／backward が無視）は狙いの 2 腕が赤）

偶然の重なりを待つのをやめ、単体の試験で決まった息継ぎに割り込む: `tests/host/run_dns_e1.sh`（dns_e1_test.c が preempt.c の代わりに pk_nosw_breathe を持ち、student.c を -DPK_NOSW_HOSTED・ASan で）。腕は clean（息継ぎ forward 3・backward 3、logits と grad は持ち主なしと全バイト同じ）・fwd-epoch（1 回目の息継ぎで別の st_forward＝cache を解放）・fwd-gen（書き手＝gen+1）・bwd-epoch・bwd-gen。master の木で ALL PASS、陰性 `-DDNS_NC_NO_DETECT`（新しい口: 息継ぎはするが 2 つの数を見ない）で epoch の 2 腕は heap-use-after-free、gen の 2 腕は FAIL、clean は PASS。試験を先に入れた時点（口が無い）では nc が NC FAIL＝試験先の赤。既定のビルドの student.o の .text は口を足す前と同じ（cmp）。CI は stop-student のジョブの [dmn-netstall] の後。限界: DMN の呼び手（sleep_rounds_resume の捨てる道・カーソル）は通らない＝それは [dmn-netstall] p1。

## 8. 第 2 段: 層の中でも息継ぐ（12-12 15:15 の回、実装者。監査待ち）

単体で区間を測ると（dns_e1_test の代役の息継ぎに時刻、M 段・n=32・ASan なし）、層 1 つ約 26 ms のうち attention は約 4 ms、**MoE が約 22 ms**。attention と MoE の間だけで割っても最長は 60→51 ms。そこで forward と backward の **MoE の token のループで 8 token ごと**（t>0）と、attention|MoE の境目でも息継ぐ（`ST_BREATHE_TOK`、既定 8）。1 パスの息継ぎは forward・backward とも 3→19 回、logits と grad は息継ぎなしと全バイト同じ。最長の区間は 70〜81→27〜28 ms（交互に 2 回ずつ、混んだ機体）。検出は同じ st_breathe_here＝run_dns_e1.sh の 5 腕が新しい点でも PASS、陰性 NO_DETECT で epoch は heap-use-after-free。adam は今どおり 1 区間（次の項目 DNS-ADAM）。

測定（容器、s1＝master 2d4fdce6、s2＝枝、同時の腕。CI の自己ホストと B6 の cert が重なり load 6〜24。結果 pk-scratch/dh/out）:

| 腕 | load | s1（第 1 段） | s2（第 2 段） |
|---|---|---|---|
| [dmn-netstall] g1（IDLE の後の 100 ms 超え）×2 | 6 | 6・13（最長 191・180） | 6・7（160・150） |
| 同 ×2、対照 s3＝s2＋`-DST_DMN_INTERVAL=1`（蒸留なし）も同時 | 18 | 44・53（425・378） | 24・24（301・387）、s3 は 0・0 |
| rowfull N3RF_PFS=1（12 台）gap の行 | 6 | 359（250 ms 超え 164） | 120（45） |
| 同、台ごとの IDLE の後 | 6 | 24〜72 | 7〜25 |
| rowfull 2 回目 | 19 | 448（259）、台ごと 46〜82 | 268（56）、台ごと 32〜57 |

読み: 蒸留なしの対照は混んでも 0 回＝gap は蒸留から。第 2 段は数を約半分に、250 ms 超えを 3〜5 分の 1 にした。0 にはならない（混んだ機体では残る区間＝adam・出力の頭・8 token 分も 100 ms を超える）。台帳の行は閉じない。p1（突き）の 2〜3.5 秒の gap は cradle probe 自身（CRADLE-PROBE-STALL）。

## 9. DNS-ADAM: adam も塊ごとに（12-12 15:15 の回、実装者。監査待ち）

第 2 段の後に残る最大の区間は adam（n_params 190 万を 1 区間、混んだ機体で 140〜530 ms を測った）。DMN のパスだけ `st_adam_step_breathing`（同じ要素ごとの式を 65,536 個の塊で、`ST_ADAM_CHUNK`）に替え、塊の境で息継ぐ。**止まるのは書き手（gen）だけ**: adam は cache を使わないので読み手の forward（epoch）では止まらない。止まったら前の塊は進んだまま・残りは触らない・dropped（書き手がバッチを捨てる）。決めたこと: 息継ぎの間の読み手（chat の kv_step）は**各重みが古いか新しいかの混ざり**を見る（新しい種類の見え方。1 歩は小さい）。他の案: 影の重みに書いて最後に入れ替え（メモリ倍）。st_adam_step 本体（他の呼び手）は変えない。

試験（run_dns_e1.sh に 3 腕）: adam-clean（29 回息継ぎ、w・mu・vu・adam_t が st_adam_step と全バイト同じ）・adam-epoch（読み手が来ても最後まで、同じバイト）・adam-gen（1 回目の境で止まる、最初の塊だけ進む）。**私の誤り**: 最初の版は epoch も渡していて読み手で止まった＝adam-epoch で赤を見てから直した。陰性 NO_DETECT で adam-gen FAIL。

測定（容器、s2＝第 2 段 756759e6、s4＝この枝、同時の腕、load 10〜22。pk-scratch/da/out）:

| 腕 | s2 | s4 |
|---|---|---|
| [dmn-netstall] g1 ×2（load 15〜17） | 25・31（最長 224・283） | **0・0** |
| rowfull gap の行（250 ms 超え）×2 | 264（48）・80（29） | 217（16）・7（6） |
| rowfull 台ごとの IDLE の後 | 36〜54・5〜15 | 26〜49・0〜1 |
| 突き p1 ×2 | 赤・赤（IDLE に入らない、0 パス） | 緑・赤 |

読み: adam が残りの大きな区間だった。突きの腕は混んだ機体では第 2 段でも IDLE に入れない（4 秒ごとの突きと閾値 5 秒、1 本ずつの s4 も同じ）＝この変更の害ではないと読むが、混んでいない所で取り直すのは監査で。

## 10. 監査-284（2026-12-13）: 第 2 段・DNS-ADAM とも PASS

- run_dns_e1.sh: 第 2 段の試験先 31efdb15 は clean・bwd-epoch・bwd-gen 赤 → 枝 ALL PASS・nc NC RED。DNS-ADAM の試験先 fc16e4c5 はビルド赤 → 枝 8 腕 ALL PASS・nc は adam-gen FAIL で NC RED
- 監査者の壊し: adam_t を塊ごとに進める → adam-clean・adam-epoch 赤（全バイト一致に歯がある）
- [dmn-netstall] を CI の設定（NS_MAX=3・NS_TAU=400）で master 688d3141 と同時に（load 14）: master は gap 84・最長 964 ms で赤、枝は 2・164 ms で ALL PASS。混んでいない所は無かった（B6 cert が走行中）。rowfull・突き p1 は取り直していない
- 問い①（書き手が来た adam は前の塊だけ進む）: 戻さない。割り込むのは書き手（gen）だけで、書き手はバッチを捨てる。残るのは「各重みが古いか 1 歩進んだか」と adam_t + 1＝中断されたバッチがパスの前半を残すのと同じ性質。sleep_rounds_resume の注釈に書き足した（1222 行の注釈は呼び出しの境目の話で、正しいまま）

## 11. CRADLE-PROBE-STALL: 卓の probe も止めない（12-13 03:05 の回、実装者。監査-285 PASS）

原因: `cradle probe`・`probe-canon` は卓（init task、優先度 1）で held の窓を読む。net_task は 3＝卓が計算している間は区間の有無に関係なく走れない（12-11 に見えた 1.4〜1.9 秒）。直し（student_shell.c だけ、hosted）: 2 つの probe の読みの間だけ卓を優先度 4（net_task のすぐ下。**監査-285: 「他の全タスクより上」は不正確**＝guard の監視タスクも 4、drpc は相手の頼みで 1〜10 のタスクを作る。どちらも重みを書かず、書き手は st_breath_broken が見る）に下げ（tk_chg_pri、弱い参照）、息継ぎの持ち主になる＝st_forward の息継ぎで net_task が入る。他のタスクは走れないので読みの間に重みは変わらない。息継ぎが別の forward か書き手を見たら（st_breath_broken）その窓を読み直す（最大 3 回）。終わりに初期優先度へ（tk_chg_pri の 0）。陰性 -DPROBE_NC_NO_YIELD。

試験 run_probe_stall.sh（`[probe-stall]`）: 1 台・蒸留なし（-DST_DMN_INTERVAL=1）・新しい赤子、probe 4 回と probe-canon 1 回、印 PS-TAIL まで net_task の 100 ms 超えの gap を数える。t0 は終わりの印と PS-TAIL の間に swim の trace がある（卓が暇になった＝gap が報告された）こと。**私の誤り**: 最初の形は終わりの印で数えるのをやめ、すぐ exit したので、溜まった probe の後の gap が出る前に終わり master でも緑だった（3 腕×2 回）。

測定（容器、3 腕を同時、load 4〜12。pk-scratch/cps）:

| 腕 | 1 回目 | 2 回目 |
|---|---|---|
| master 07f5c7df＋試験 | 赤: gap 5 回 4,678〜5,485 ms | 赤: 3,840・25,317 ms |
| 枝 feat/probe-yield | ALL PASS gap 0 | ALL PASS gap 0 |
| 陰性 PROBE_NC_NO_YIELD | 赤: 5 回 1,709〜5,022 ms | 赤: 5,486・25,158 ms |

probe の値は全腕で同じ（probe_loss 5.5270・canon_probe 5.5170）。12-11 の場面（蒸留あり、[dmn-netstall] NS_POKE=1、同時 2 腕）: master は IDLE の後の gap 11 回（2,059〜7,402 ms）、枝は 0 回（9 パス・捨てた 2）。

限界: 他の重い卓の動詞（`student`・`student quant`・`baby merge` など）は今も net_task を止める（同じ形で直せるが、重みを書く動詞は読み直しでは済まない）。卓の優先度を初期値に戻すので、卓が別の優先度で動いていた場合は戻し先が違う（今はそういう道は無い）。

**監査-285（12-13 05:50 の回）PASS**: 4 腕同時×2 回（load 4）: master のカーネル＋枝の試験 赤（gap 3,355〜4,271 ms）・枝 ALL PASS（gap 0）・陰性 PROBE_NC_NO_YIELD 赤・**監査者の壊し -DPROBE_PRI=2（息継ぎはするが net_task の上） 赤**（3,233〜4,126 ms）＝下げることと息継ぐことの両方が要る。値は全腕で probe_loss 5.5270・canon_probe 5.5170。蒸留ありの場面は取り直していない。優先度 4 の注釈を直した（guard の監視タスクも 4）


## 12. CONSOLE-VERB-STALL 第 1 切れ: `student quant`・`student loss`（12-13 12:30 の回、実装者。監査待ち）

- 直し: `student quant` は複製・丸め・2 回の読みの全部を probe と同じ形（優先度 4・息継ぎ）で。`student`・`student loss` の読み（前・後）も `heldout_loss_probe`。値は同じ。書く動詞（`student` の蒸留・baby merge）は触らない
- 試験 `[probe-stall]` に `PS_VERB=quant`（`student quant 8 row` を 4 回と `student loss`、間 14 秒）。同時 4 腕×2 回（load 1〜5）: master のカーネル＋枝の試験 赤（5,037〜5,617 ms が 5 回）／枝 ALL PASS（最長 191・212 ms が 1 回）／陰性 `-DPROBE_NC_NO_YIELD` 赤（4,806〜5,960 ms）／probe の腕 緑（gap 0）。値は全腕で fp32 5.5270・q 5.5270
- 最初の形（間 6 秒）は load 7 で命令が溜まり t0 が 3 腕とも測れなかった＝間を 14 秒に
- 限界: `student loss` の held-indep の照合（読みの前）は優先度 1 のまま＝枝の 191〜212 ms の 1 回はそこ。新しい切れにはしない（線の内側）
- **監査-286 FAIL → 直し（12-13 17:20 の回）**: 監査の同時 5 腕×2 回で枝が 1/2 赤（261・522 ms、どちらも held-indep の照合の直後）＝上の限界は線の内側ではなかった。2 つの照合（st_held_check・st_held_check_record、重みは読まない）も優先度 4 の区間に入れた（7d66a8bf）。同時 4 腕×3 回（load 5.2〜6.4、/build/a287/cvy2.sh）: master 赤 3/3（最長 7,416〜10,974 ms）・前の枝 7400f082 は最長 457・248・360 ms（100 ms 超が毎回 1 回、1/3 赤）・**直した枝 ALL PASS 3/3（100 ms 超 0 回、最長 0 ms）**・陰性 赤 3/3。値は全腕 fp32=q=5.5270
- **監査-287（12-13）PASS → master**: 同時 4 腕×3 回（load 8〜10、build_all を nice 10 で並べた）: 枝 bf145e80 は 3/3 ALL PASS（100 ms 超 0 回）、master 赤 3/3（最長 67.6〜70.2 秒）、陰性 NO_YIELD 赤 2/2（68.7・71.9 秒）、監査者の壊し b1（quant の区間を外す）61.9 秒赤・b2（student の前後の読みを戻す）7.2 秒赤・b3（held-indep の 2 照合の区間を戻す＝直しを外す）514・430 ms 赤。値は全腕 5.5270。注: b3 の赤は線 400 ms を 1〜3 割超えるだけ＝held-indep の部分の歯は薄い（混みが軽いと緑になりうる）。最初の 2 回は監査者が B6 の試験を重ねて load 15〜16、全腕 t0-idle 赤で UNMEASURABLE（数えない）

## 13. 閉じる条件の測り（12-13 21:10 の回、実装者。閉じるのは監査者）

台帳の 3 条件（inbox #51 の 4）を測った。(1) master 1c2effd8 の rowfull N3RF_PFS=1 を 2 本同時×2 回（12 台、load 3〜7、容器 /build/nsc）: 台ごとの IDLE 後の 100 ms 超え 0〜3 回（中央値 0・0・1・1）、500 ms 以上 0 回。読み（門ではない）: run_yield 2 本を横で回して load 4〜9: 0〜6 回（中央値 2.5・3・2・2.5）、500 ms 以上 0＝混むと線（3）ちょうど。12-12 の load 15〜22 の場面は取り直していない (2) CONSOLE-VERB-STALL は監査-287 で master (3) GitHub の CI 49106572144: [dmn-netstall] 素 0 回・陰性（線 50 ms）40 回（1 パス約 81 ms）、[probe-stall] 素 0・陰性 1,946 ms、quant 素 0・陰性 3,921 ms

## 14. 監査-288（12-13 23:1x）: 閉じた

(1) を監査者が取り直した（master 1c2effd8、rowfull N3RF_PFS=1 を 2 本同時×2 回、load 6〜7、/build/a288/au1）: 4 本×6 台すべて IDLE 後の 100 ms 超え 0 回・500 ms 以上 0 回、計測は生きている（[wrtt] 行 570、gap は rtl8139.c の 100 ms 超えで印字）。(3) は CI 49106572144 の一次ログで素 0・陰性 40 を確認。(2) は監査-287 で master。3 条件とも満ちた＝台帳 DMN-NETSTALL を閉じた。限界: 12-12 の load 15〜22 の場面は取り直していない。深追いは新しい行で
