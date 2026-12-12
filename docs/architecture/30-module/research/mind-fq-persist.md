# 知識の記録が死を越える（mind.fq、設計と合否）

2026-11-29 04:15 の回。コードはまだ無い。合否は実装の前に固定。試験 tests/host/run_mind_fq_survive.sh。

## 1. 見つけたこと
1-5 の試験（run_mind_snapshot.sh）の s4-facts: kill -9 の後、重み rw[] は mind.rw から戻る（r3 の枠の id は同じ）のに、facts の枠は空（sha256 の空＝e3b0c4…）。知識の待ち行列 r3_fq と、その先生の表 mq_lprov・mt_rprov は RAM だけ。だから再起動の後、`mind ask sky` は重みで blue と答えるが、`mind explain sky` は「none held」、`mind provenance` は 0 件＝**事実が自分の記録より長生きする**（台帳 PROV-LIFETIME の (1) と同じ形。行の「再起動では非対称は無い、rw[] も RAM」は mind.rw より前の文で、今は古い）。全体の決まり 5（原本が本体、重みは司書）に反する。

## 2. 作る形（hosted だけ）
- 専用の durable ファイル "mind.fq"（mind.rw と同じ pfs_dur_write、temp＋rename）。中身: 見出し（magic・版・R3_FQ_MAX・R_NPAIR・vocab の content id・crc32）＋ r3_fq[]・r3_fq_n・r3_fq_seq・mq_lprov[]・mt_rprov[]
- **書くのは記録が変わったとき**: teach の着いた時（PENDING のまま）、眠りの丸め（state・rounds・yhat）、追い出し、salience の加算。mind.rw のような「眠りの後だけ」にしない（F3: 眠る前に死んでも記録は残る）。同じ中身なら書かない（sha256 を覚える）
- 起動で mind.rw の後に読む。見出しが合わなければ拒んで 1 行（mind.rw と同じ扱い）。PENDING の事実は戻った後も眠りで固まり続ける（F4）
- 戻した後の r3_fq_seq は戻した値から続ける（F5、seq の衝突は先生の表を取り違える）
- ベアは触らない（crown 全バイト同じ）

## 3. 合否（master では F が全部赤）
F1 explain・F2 provenance（1 件・taught here）・F3 早い kill でも explain・F4 戻った PENDING が `mind wait` の後 RETAINED・F5 seq が続く。
（同じ回の実装で試験を 2 か所直した。線は同じ: ① F3 の「teach の 1 秒後に kill」は、新しい node の最初の teach が先に下地の学習（容器で 12 秒）をするので何も教わっていなかった→[teach-arrival] を待ってから kill ② F4 の [teach-live] は「最後の teach から 10 回」を数えるので、回数が済んだ状態で戻ると届かない→前後の explain の PENDING→RETAINED で見る。直した試験も master では F1〜F5 が赤）C1（ask が blue）は 1-1 の対照で新しい主張ではない。陰性 `-DR3_NC_FQ_NOPERSIST`（書かない）で F1・F2・F3 が赤。

## 4. 限界（先に書く）
- 書く回数が teach ごとに増える（mind.rw の flash 摩耗の注と同じ種類、ファイルは約 1 KB 台）
- 1-3a の履歴 mc_hist と want の表は入れない（次の版）
- 群れの他の台から来た事実の出どころは mt_rprov の prov_head だけ戻る（名前の解決は self/prov の複製しだい）

## 5. 相手から届いた事実もその場で書く（UNFQ、2026-12-12）
feat/next 0b686860 で undo-net の w2 が赤（B の 2 回目の命が green、mind.mc の記録は blue へ戻った）。mind.fq を書くのは shell の teach/ask/undo と眠りの回（dmn.c）だけで、mind_net_task が受けた teach と REVISE は次の眠りの回まで書かれず、混んだ runner で kill -9 が先に来た。直し: mind_net_task が受け終わって門を返す前に R3_FQ_SAVE（中身が同じなら書かない）。試験: 眠りの回の保存を殺した版 `-DDMN_TEST_NO_FQ_SAVE` で undo-net（直す前は w2 赤、直した後は ALL PASS）、陰性 `-DUNFQ_NC_NET_NOSAVE` で w2 赤。限界: mind.mc が先に書かれるので、その 2 つの間の kill はまだ食い違う。
監査-279（限界つき PASS）: 容器で試験先 c2c0ee82＋印は w2 赤 2/2、直し＋印は ALL PASS 2/2、＋陰性は w2 だけ赤、plain は ALL PASS。**試験の穴**: 保存を learn の枝（初めて届いた事実）だけに移した壊しが 2/2 で ALL PASS＝undo で値が learn のときの blue に戻るので、REVISE の道の保存を見分けられない（直し自体は全部の道で書く）。green の REVISE の後・undo の前に kill して green を持つかを見る段が要る（UNFQ-REVISE-TEST）。PK_NOSW の中の書き込みは中身が変わった受けだけ（R3_FQ_MAX 4、temp+rename+fsync）。
