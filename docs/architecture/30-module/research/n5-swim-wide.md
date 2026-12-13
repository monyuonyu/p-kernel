# N5-SWIM-WIDE: 広い番号の台が入ると SWIM の受けが跳ねる（設計 12-14、実装はまだ）

## 1. 仕組み（swim.c を読んだ。数は監査-288 の 96 台の記録）

1 秒の回ごとに、各台が**ブロードキャスト**で送るもの（relay は全台へ配る＝1 本が N−1 台の受けになる）:

| 送り | 誰が | 96 台（狭い 64＋広い 32） | 64 台（全部狭い） |
|---|---|---|---|
| v1 の beacon（swim_task） | 全台 | 96 | 64 |
| v2 の beacon（swim_wide_tick） | 広い番号を知る台＝全台 | 96 | 0 |
| v2 の PING（swim_wide_ping_next、次の広い台へ） | 全台（swim_wide_self_id は狭い台でも自分） | 96 | 0 |
| v2 の ACK（swim_wide_rx が答える） | PING を受けた台 | 96 | 0 |
| 広い台から狭い台への PING・ACK（swim_wide_ping_narrow） | 広い台 | 32＋32 | 0 |

1 台の受けの見込み ≒ 448×95/96 ≒ **443 枠/秒**（実測 455、表 264 の腕 456）。64 台は v1 の beacon と 1 対 1 の PING・ACK だけで ≒ 65 枠/秒（4.3 KB/s）。＝跳ねの根は、**1 対 1 の v2 PING・ACK もブロードキャストで送ること**（注釈「no wide address has to route」）と、噂を運ぶだけの狭い台の v2 beacon が毎秒全台へ行くこと。v1 の beacon は台数に比例（96/64＝1.5 倍）で、これだけで V2 の線 1.20 倍を超える。

## 2. 直しの案と選んだもの

- **(a) v2 の PING・ACK を相手の聞こえた番地へ 1 対 1 で**: PING は wide_st[s].ip（その台の beacon が来た番地）、ACK は PING が来た番地へ。番地が 0 なら今どおりブロードキャスト。来た道へ返すので届く（N5ARPM で hosted の MAC は IP から作る）
- **(b) 狭い台の v2 beacon を 4 回に 1 回に**: 広い台の生死は本人の beacon だけで決まる（swim_wide_rx の「噂は生かさない」）＝狭い台の噂を減らしても SUSPECT・DEAD の時刻は変わらない。発見が最長 3 秒遅れる
- (c) v1 の beacon の間隔を台数で伸ばす: 1 台の受けを一定にできるが、beacon が「送り手を ALIVE にする」役を持つ（region・N4）＝影響が広い。**今回は採らず別の切れ**にする

**選ぶ: 第 1 切れ＝(a)＋(b)**。見込み ≒ v1 96＋広い台の beacon 32＋狭い台の beacon 16＋1 対 1 の受け約 5 ＝ **約 150 枠/秒**（64 台の 2.3 倍。V2 の 1.20 倍には (c) が要る、と正直に書く）

## 3. 門と陰性（測る前に固定）

- W1: 96 台（狭い 64＋広い 32、load 8 未満）で狭い台の SWIM 7375 の受けの中央値 ≤ 200 枠/秒、広い台 ≤ 220
- W2: 64 台（全部狭い）の SWIM の受けが master と ±10% 以内（v2 の道を通らない＝同じはず）
- W3: 96 台で広い台の「-> SUSPECT」0 行、領域の一致 96/96、広い台ごとの v2 の RTT の標本が窓 60 秒で 10 以上
- 陰性: `-DN5SW_NC_BCAST_PING`（PING・ACK をブロードキャストに戻す、見込み 336）と `-DN5SW_NC_NARROW_EVERY`（狭い台も毎回、見込み 229）でそれぞれ W1 赤
- 単体: swim の自己試験で、番地を知る広い台への PING が udp の宛先＝その番地（tap に宛先を足す）
- 重いので木〜日に（#51 (b)）。比べる腕は同時に
- 注: いまは広い台の PING・ACK も全台でその台を ALIVE にしている（direct）。(a) の後は beacon の毎秒だけ＝SUSPECT 6 秒の内。同じ番号に 2 つの鍵の場面（relay の席は最後に話した方）は 1 対 1 だと片方にしか届かない＝idpin の試験も回す

## 4. 実装の記録

- **第 1 切れ（12-14 00:45 の回、feat/n5-swim-wide、監査-289 PASS で local master）**: (a) swim_wide_send に宛先（PING は wide_st の聞こえた番地、ACK は PING が来た番地、狭い台への PING は pk_node_ip、0 ならブロードキャスト）(b) swim_wide_narrow_due（狭い台の v2 beacon は 4 回に 1 回）。`nodes wide` に [n5sw-ack]・[n5sw-ping]・[n5sw-zero]・[n5sw-beacon]: 試験先 d1d03dd0 で ack・ping・beacon が赤（zero は緑）→ 枝で PASS、陰性 BCAST_PING は ack・ping だけ、NARROW_EVERY は beacon だけ赤、idpin ALL PASS。4 台（狭い 2＋広い 2）を master と同時に 50 秒: 広い台の RTT の標本 19〜20・38〜39 で master と同じ、SUSPECT・DEAD 0＝1 対 1 でも relay を通って届く。**限界**: 狭い台への PING の宛先は単体では見ていない（式 pk_node_ip）・受けの枠の数（W1〜W3）は未測定（木〜日）
- **監査-289（12-14）**: 試験先 d1d03dd0 で ack・ping・beacon 赤、合流の木で `[swim-wide] PASS`、陰性 2 つはそれぞれ自分の検査だけ赤、`nodes idpin` ALL PASS、n2-mix（素・X3）ALL PASS、crown 不変（swim_wide は `_TK_HOSTED_LIBC_` の中）。監査者の壊し（広い台への PING の宛先を聞こえた番地 e->ip ではなく式 pk_node_ip(target) に）は **[n5sw-ping] では緑・[n5sw-zero] だけ赤**＝自己試験の作り物の番地が式の番地と同じで、ping の検査は「聞こえた番地か式か」を見分けない（限界。hosted では両者は同じなので害は小さい）。run_n2c_wide.sh（45 分）は監査では回していない＝CI に任せる
