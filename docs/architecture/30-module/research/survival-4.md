# 1-7 生存の 4 段階の証明（設計、2026-11-29、最初の切れの試験先だけ）

外部レビュー §63・§64: 体が生きることと心が生きることは別。4 段階を別々に確かめる。

## 1. 4 段階と、今ある証明

| 段 | 何が起きても | 今ある試験（中身は各試験の頭） | 残り |
|---|---|---|---|
| S1 | 1 つのタスクが落ちる（プロセスは続く） | 約束ごとの試験 tkconf・RNG0 の見張り | 心の側の試験は無い |
| S2 | プロセスが kill -9 で死ぬ（同じ店で起き直す） | run_mind_snapshot.sh s4（枠が全部同じ）・run_mind_fq_survive.sh | **書き換えの記録**（下） |
| S3 | 群れの一部が死ぬ | run_knowledge_survival.sh（1-8、教えた台ごと殺す） | 出どころの名前が残るか |
| S4 | 心を変える出来事（書き換え・忘れ・重みの更新・巻き戻し・仲間の出入り・分断） | 1-3 の conflicts（RAM の中だけ）・1-5 のスナップショット | 出来事の記録が死を越えるか |

## 2. 最初の切れ: 書き換えの記録が kill -9 を越える

`mind teach sky blue` の後に `mind teach sky green` で、`mind conflicts` は「blue は green に置き換わった」を持つ（1-3a）。**その記録 mc_hist は RAM だけ**（r3_incontext.c、mind.fq に入っていない）＝kill -9 の後は「blue だった」ことが消える。決まり 5（原本が本体）と決まり 11（一生分を残す）に反する。今の値 green は mind.fq で戻る（FQ）。

## 3. 合否（作る前に固定、tests/host/run_survival4.sh、1 台・同じ店で 2 つの命）

- **V1 before**（対照）: 命 1 の `mind conflicts` が 1 kept・blue→green
- **V2 survives**: 命 2（kill -9 の後）の `mind conflicts` が同じ 1 件（blue が green に、taught here）を持ち、`mind ask sky` に「conflict history: … "blue"」が出る
- **V3 current**（対照）: 命 2 の `mind explain sky` が current "sky" -> "green"
- **V4 snap**（対照）: 命 1 で書き換えの前後に取ったスナップショットは facts の枠が違う
- 陰性（実装が作る）: `-DMC_NC_NOPERSIST` で V2 赤

master の kernel（容器）で V2 だけ赤（命 2 は「conflicts: 0 kept」）、V1・V3・V4 は緑を確かめた。

実装（同じ回、監査は別の回）: mc_hist の輪全体を mind.mc に、記録が足される・変わるたびに書く（約 0.6 KB、書き換えはまれ）。起動で mind.fq より先に読む。大きさか印が違う file は断って空から（1 行で言う）。at_ms は前の命の時計のまま。

## 4. 限界

- 1 台・自分で書き換えた場合だけ。網から来た書き換え（remote REVISE）と mind/hist は次の切れ
- （11-29 二つ目の切れ、穴の試験）run_survival4_net.sh: 2 台＋中継で A の remote REVISE（green from node 1）と B の失った値の出どころ（blue from node 0）が両方の kill -9 を越える。master で緑（記録は全部 mc_add→mc_persist を通る）、NOPERSIST で n2・n3 赤。mind/hist で届いた記録の道（5297 行あたり）はまだ見ていない
- 忘れ（forget は試験用の命令しかない）・巻き戻し（命令が無い）・分断は、まだ道が無い＝試験も無い
- （2026-12-01、穴の試験 test/1-7-part）分断: run_mind_conflicts.sh の rule の腕の形（中継 3 つ、B を殺して A と C が RH で会う）で、C の「blue を拒んだ」記録と A の「blue→green」記録が両方の kill -9 を越える。master で緑 2/2、MC_NC_NOPERSIST で p2・p3 だけ赤。限界: 分断の最中に kill -9 する形・分断の両側で同じ鍵を書き換える形はまだ見ていない
- （11-29 三つ目の切れ、穴の試験）run_survival4_hist.sh: A・B が sky の書き換えの記録を作り、後から来た C が green を持って mind/hist で記録を「heard as history from node X」として受け、C の kill -9 を越える。master で緑 2/2（103・121 秒）、NOPERSIST で h2 だけ赤、MH_HIST_IGNORE で h1 赤。これで記録の 3 つの道（自分・網の REVISE・mind/hist）が全部 kill -9 を越えると試験で固定した。残る 1-7: 忘れ・巻き戻し・分断（道がまだ無い）

## 5. 忘れの切れ（2026-11-30 22:00 の回、枝 feat/1-7-forget、試験先）

§4 の「忘れは道が無い」は言い過ぎだった。事実の列（R3_FQ_MAX 4）が満ちると、一番目立たない（同じなら一番古い）RETAINED の事実が押し出される（LM-13、[r3-fq] EVICT）。これが製品の忘れ。ただし残るのは画面の 1 行と galaxy の EV_FORGET だけで、`mind explain` は「none held（教わっていないか押し出された）」としか言えず、kill -9 の後は何も残らない。決まり 11 と 3-4（忘れても「覚えて、あとで忘れた」は経歴に残す）に反する。

- 作るもの: 押し出すときに、その事実の束ごとに鍵・値・教え手（`mind explain` の learned: と同じ）・その事実の seq を、忘れの記録（小さな輪）に足し、足すたびに永続（mind.mc と同じ型の別のファイル）。`mind explain <key>` は current の後に「forgotten: "<key>" -> "<val>" (<教え手>, local seq N)」を出す。記録は事実を戻さない（重みが答えるのは `mind ask` の票だけ）
- 合否（tests/host/run_survival4_forget.sh、1 台・同じ店で 2 つの命）: F0 押し出し（VOID の見張り）、F1 命 1 で forgotten の行、F2 命 2（kill -9 の後）でも同じ行、F3 night の current（対照）、F4 命 2 でも sky は none held。master で F1・F2 赤
- 陰性（実装が作る）: -DMF_NC_NORECORD で F1 赤、-DMF_NC_NOPERSIST で F2 だけ赤
- 限界（先に書く）: 輪が満ちたら古い忘れから落ちる（数を言う）。網の仲間はこの記録を受け取らない。巻き戻し・分断はまだ道が無い
- （監査-253、2026-12-01）FAIL: mind.mf は magic・大きさ・next だけを確かめ、記録の中身を見ない。記録 0 の値を 200（語彙 64）にした mind.mf で `mind explain sky` が SIGSEGV（毎回の起動で落ちる、ファイルは残る）。鍵 200・教え手の種類 77 は落ちない（鍵は k と比べるだけ、種類は teacher unknown）。穴の試験 run_survival4_forget_badfile.sh（b1〜b3、2b25ed43 で b1 だけ赤）。直しは実装の回: 読むときに鍵・値・種類の範囲を見て、外れた記録を捨てるかファイルを断る
- （2026-12-01 03:10 の回、fix/mind-rec-badfile、監査待ち）直し: mind.mc と mind.mf の両方で、読むときに鍵・値・教え手の種類が範囲外の記録を捨てて数を言う。加えて記録を表示する所（mc_print・explain の forgotten・mind/hist の送りの行）は語彙に無い語を "?" と出す。2 層はどちらか 1 つで落ちない（陰性 MREC_NC_NORANGE・MREC_NC_NOQMARK、両方で元の落ち）。mind.mc の穴の試験 run_survival4_badfile.sh（c1〜c4）。台帳 MIND-REC-BADFILE

## 6. 巻き戻しの切れ（2026-12-08 02:55 の回、枝 feat/1-7-undo）

§4 の「巻き戻しは命令が無い」は正しかった（`mind teach` で前の値を教え直すと普通の書き換えになり、戻したことは残らない）。pfs の read_at（selfc-ring3 の版の戻し）は心の道ではない。

- 作るもの: `mind undo <key>`。書き換えの記録（mc_hist）のうち、その鍵の一番新しい記録が「ここで見た・今の値を作った・それ自体が undo でない・届いて拒んだ値でない」なら、失った値を `mind teach` と同じ道で戻す（新しい seq と stamp・prov・region へ伝える）。網の仲間には普通の書き換えに見える。理由は記録の `why`（MC_REC の詰め物だった 1 バイト、mind.mc の大きさは同じ）にだけ持ち、mc_print が「, by mind undo」と出す（explain と conflicts の両方）。戻せないときは理由つきで「nothing to take back」
- 合否（作る前に固定、tests/host/run_survival4_undo.sh、1 台・同じ店で 2 つの命）: u1 命 1 で undo の行・current blue・undo の印の付いた記録、u2 命 2（kill -9 の後）も同じ、u3 2 回目の undo は何も戻さない（redo にしない）、u4 教えていない鍵・書き換えていない鍵は理由つきで断る、u5（対照）teach の書き換えには印が付かない。master で u1〜u4 赤・u5 緑
- 陰性: -DMC_NC_UNDO_NOWHY で u1 赤、-DMC_NC_NOPERSIST で u2 と u5 赤（u5 の命 2 の半分も記録を読む）・u1 u3 u4 は緑
- （読みだけ、12-08）S3 の「出どころの名前が残るか」: 教え手の名前（mt_rprov の origin_node）は番号で持ち、教え手が死んで行が別の番号に渡っても r3_row_clear の消す表に入っていない＝行の再利用では消えない。生きた試験は無い（run_knowledge_survival.sh は CI の外で、名前は見ていない）
- 網（穴の試験 run_survival4_undo_net.sh、2 台＋中継）: A の undo で B も blue に戻り（B の記録は green from node 0 → blue from node 0、undo の印なし）、B の kill -9 を越える。直し 2/2 ALL PASS、master で w1〜w3 赤、NOPERSIST で w2 だけ赤
- 同じ書き換えの 2 回目（監査-264 の穴、試験 run_mind_repeat.sh r1〜r4、12-08 06:25 の回の直し fix/mind-repeat）: blue→green を 2 回教えると、mc_add が 2 回目を 1 回目の記録に畳み（conflict again）、undo は輪の位置で古い記録を取って断っていた。ここで見た書き換えは、失った値の seq（lost_seq）が同じときだけ畳む（届いて拒んだ値・聞いた記録は前のまま畳む）。陰性 -DMC_NC_FOLD_REPEAT
- 監査-266（合わせた木 audit/a266）: 限界つき PASS。監査者の r5（sea calm→rough→deep→rough、undo は deep に戻す）を足した＝r2 だけでは一番新しいものと一番古いものを見分けられなかった。m_undo が一番古い記録を取る壊しは r5 で赤 2/2。輪は 8 つで、1 つの鍵の書き換えが続くと他の鍵の記録が押し出され、その鍵は undo できなくなる（探りで確かめた）。仲間から聞いた記録の畳み（heard_from の節）を外す壊しは surv4-hist も gen0_b の H2 も緑＝この節を見る試験は無い
- 限界（先に書く）: 戻せるのは一番新しい 1 つだけ（もっと前まで戻すのは無い）。網の仲間は「undo だった」を知らない（why は網に載せない）。重みは戻さない（記録の値を戻し、眠りがまた学ぶ）。分断の最中の kill -9 は §4 のまま
