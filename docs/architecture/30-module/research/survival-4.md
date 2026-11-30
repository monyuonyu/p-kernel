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
