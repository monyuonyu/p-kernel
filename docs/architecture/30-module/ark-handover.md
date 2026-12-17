# 方舟の入口 v1.1: 継ぐ人へ渡す（設計メモ）
<!-- vmodel rung: OPEN -->
<!-- vmodel certs: - -->

2026-11-06。ark-entry.md §2 の 5 の続き、全体の決まり 12。R-ARKKEY は期限（11-06 19:56）までに答えが無く、おすすめで書いた。実装は v1 の E3 の後。

## 1. 預ける（「継ぐ人に」の記録を書いた時点）

- 記録の鍵 K を Shamir の秘密分散（GF(2^8)）で n 個に分け、分け前 s_i を預け先 i の X25519 の公開鍵に包んで p-fs に置く。K は本人にだけ包む（v1 と同じ）
- 預け先は書いた時点の region のメンバ（本人を除く）から n = min(5, 仲間の数) 台、k = ⌊n/2⌋+1（過半数）。**n < 3 なら「継ぐ人に」は書けない**と本人に出す（2 台は k=2 で 1 台失えば封印、k=1 なら 1 台で読める。3 台は k=2 で 1 台失っても渡せる）
- 継ぐ人は `self/heir`（本人の Ed25519 の署名つき）に公開鍵と待ちの期間 W（既定 180 日、最短 30 日、本人が変える）

## 2. 渡す

1. 継ぐ人が申し出を送る（継ぐ人の鍵で署名、`self/heir` の版を指す）。照合はその預け先が知る**最新の** `self/heir` で、鍵が無ければ捨てる（指された古い版ではない）
2. 各預け先は受けた時刻から自分の時計で W 待つ。その間に本人の署名つきの新しい版か取り消しを見たら捨てる。**「新しい」は `self/rec` か `self/heir` の版の番号が、申し出を受けた時点で預け先が知っていた最大より大きいこと**（名前ごとに見た最大を覚える。継ぐ人を直すのも本人が生きている印＝残った継ぐ人の申し出も捨てる）。時刻では決めない＝古い版の再送で止められない
3. W が過ぎたら s_i を継ぐ人の公開鍵に包み直して返す
4. 継ぐ人は k 個集めて K を戻す

## 3. 預け先が減る

- 本人の端末が生きている間: 週に 1 回 SWIM で預け先の生存を見て、k+1 台を下回れば新しい鍵 K' で包み直して n 台に分け直す（限界は §4）
- 本人の端末が無くなった後は分け直せない＝生き残りが k を下回ると永久に封印

## 4. 守れないこと（消せない限界として文書と画面に）

- k 台が示し合わせれば待たずに読める
- 本人が亡くなったかどうかは分からない。分かるのは W の間に新しい版が無いことだけ
- k 台の時計を同時に進められると待ちが短くなる
- 預け先が本人の新しい版を受け取れない（網が分かれた）と、本人が生きていても W の後に渡る（外した継ぐ人にも）
- 預け先の Ed25519 はノードの鍵で、人の身元ではない（Sybil は #9 の 4）
- **分け直しは昔の版を読めなくしない**: 原本は消さない（ark-entry §2 の 1）ので K で包んだ昔の版は残り、古い預け先 k 台で読める。守るのは分け直しの後の版だけ
- 継ぐ人が複数なら `self/heir` に並べ、どの鍵の申し出でもよい（W は申し出ごとに数える）。決まり 12 の「長く途絶え」は W の間に新しい版が無いことで見る

## 5. 合否（実装より先に固定、壊したら赤）

- **H1**: k 個で K が戻る、k−1 個の組はどれも戻らない（n=3〜5 の全部の組）
- **H2**: W の前の申し出には分け前が出ず、W の後には出る（時計を差し替える試験）
- **H3**: 待ちの間の本人の新しい版（`self/heir` だけの直しも）で申し出が捨てられる。申し出の前からある版の再送では捨てない
- **H4**: 知る最新の `self/heir` に無い鍵の申し出は捨てる（古い版を指しても）。待ちの間に外された人にも渡らない
- **H5**: 分け直しの後に書いた版は、古い分け前を k 個集めても読めない（昔の版は読める＝§4、それも見る）
- 陰性: 待ちを見ない・新しい版を見ない・鍵を見ない・時刻で新しさを見る・申し出が指す版で照合する・`self/heir` の版を新しさに数えない、の 6 ビルドでそれぞれ H2・H3・H4・H3（再送）・H4（古い版）・H3（継ぐ人だけの直し）と H4（待ちの間に外す）が赤

## 6. 順番

v1 の E3 → Shamir の部品と H1 → 申し出と待ち（H2〜H4）→ 分け直し（H5）→ 画面（W と限界を見せる）

## 7. 実装の記録

- **第 1 切れ（2026-12-13、feat/ark-shamir、監査待ち）**: `arch/common/ark_shamir.c`（GF(2^8) は 0x11B、表なしの掛け算、係数は呼び手が渡す＝試験は決定的）。試験 `tests/host/run_ark_shamir.sh`（ASan＋UBSan）: [arks-gf] FIPS-197 の積と逆元の一意、[arks-h1-k] n=3〜5・k=2〜n の全部の k 個の組 164 通りが戻る（順を逆にしても）、[arks-h1-km1] k−1 個の組 200 通りはどれも戻らない、[arks-len1]、[arks-args]。試験先＝中身の無い部品で 5 件とも赤。陰性: LOW_DEGREE→h1-km1、X_BY_INDEX→h1-k と len1、GF_NO_REDUCE→gf・h1-k・len1。製品からはまだ呼ばない＝crown 不変。次は申し出と待ち（H2〜H4）
- **第 2 切れ（2026-12-13、feat/ark-heir-wait＝第 1 切れの上、監査待ち）**: `arch/common/ark_heir.c`＝預け先 1 台の判定（時計と署名の確かめは呼び手）。申し出は知る最新の `self/heir` の鍵だけ、受けた時刻から W で渡す、待ちの間に受けた時点の最大より大きい `self/rec`・`self/heir` の版を見たら捨てる（印を残し W の後も渡さない）。試験 `run_ark_heir.sh`: H2（W−1 で待ち・W で渡す、180 日と 30 日）・H3（rec・heir だけの直しで捨てる／再送と古い版と申し出の前の新しい版では捨てない）・H4（古い版にだけある鍵・外された鍵の申し直しは断る、待ちの間に外された人に渡らない）・複数の継ぐ人・引数。試験先＝空の部品で 8 件とも赤。§5 の陰性 6 つ: NO_WAIT→h2、NO_NEWER→h3-rec・h3-heir・h4-removed、NO_KEY→h4-key、BY_TIME→h3-resend、OFFER_VER→h4-key、HEIR_NOT_NEWER→h3-heir・h4-removed。**監査-286 FAIL の直し（2026-12-13）**: 捨てた申し出の行が印のまま残り、同じ継ぐ人が後で申し出直しても永久に DROPPED だった＝捨てた後の申し出は新しい申し出として受けた時刻から W を数え直す（待ち中の再送は最初の時計のまま）。試験 [arkh-h3-reoffer]（試験先 dbbb0a1b で赤）、陰性 REOFFER_LOCK・RESEND_RESETS（NO_WAIT・NO_NEWER も h3-reoffer で赤）。限界: 版の番号は 32 ビット（捨てた印に最大値を使う）、申し出の前に self/heir を知らない預け先は断る。製品からはまだ呼ばない。次は分け直し（H5）と p-fs・SWIM への配線
- **第 3 切れ（2026-12-13、feat/ark-reshare＝第 2 切れの上、監査待ち）**: `arch/common/ark_reshare.c`＝本人側の数と分け直し（新しい鍵と係数は呼び手）。試験 `run_ark_reshare.sh`（ASan＋UBSan）: [arkr-plan] 仲間 0〜2 は断る・3→n3k2・4→n4k3・5 以上→n5k3、[arkr-need] 生存が k+1 未満で分け直す、[arkr-h5] 5 台で版 1 を K で封じ、3 台失って 4 台に K′で分け直し版 2 を封じる＝古い分け前の k 個の組（と 5 個全部）11 通りは版 1 を全部開け版 2 はどれも開けない、新しい組 4 通りは版 2 を開ける、[arkr-same] 今の K と全部 0 の鍵は断る（集合は変えない）、[arkr-args]。試験先＝空の部品で 5 件とも赤。陰性: REUSE_KEY→h5・same、NEED_AT_K→need、K_HALF→plan・h5（h5 は k=3 も見る。予想は plan だけと書き損ね、走らせて直した）。限界: K′が本当に新しい乱数かは呼び手（ここでは同じ値と 0 だけ断る）。週 1 の SWIM の生存の数え方と p-fs への置き方は次
- **監査（第 1〜3 切れと §8）**: 監査-286 で第 1 切れ 限界つき PASS・第 3 切れ PASS、第 2 切れ FAIL（申し出直しの締め出し）。**監査-287（12-13）で第 2 切れの直しと §8 の設計 PASS → master**。直しは試験先 dbbb0a1b で [arkh-h3-reoffer] だけ赤、監査-286 の再現 hw_reoffer.c は枝で RELEASE、監査者の壊し（申し出直しの判定で「印つき」だけを見て、まだ poll されていない新しい版を見ない）で h3-reoffer の (b) 赤。陰性 8・reshare・shamir も狙いどおり。§8 の根拠（`self/` は台に留まる＝SELF-REF-REGION-SHARED の直し）は pfs_dag.c で確かめた。**第 1 切れの限界（監査-286 の壊し b2）**: 係数を全バイトで共有する壊しが緑＝試験はバイトごとに別の係数を使うことを見ていない（1 つの分け前からバイト同士の差が漏れる形を見逃す）。今の実装の添字は正しい。係数は呼び手が渡すので、配線の 4b で乱数からバイトごとに取ることを試験に足す

## 8. 製品への配線の切り方（12-13 17:20 の回の設計、実装はまだ）

§1 は「分け前を預け先の X25519 の公開鍵に包む」と書くが、**他の台の ark の公開鍵を知る道が今の製品に無い**（ark_rec.c の ark_pub は自分の封にしか使っていない）。順番:

1. **4a 鍵の知らせ**: `self/` の名前は台ごとに閉じている（pfs_dag.c の SELF-REF-REGION-SHARED、他の台から読めない）ので、region に広がる名前 `arkpub/<台の番号>` に「ark の公開鍵＋その台の Ed25519 の署名」を置く。名前は新しい seq が勝つ＝誰でも上書きできるので、**読む側は署名をその台の Ed25519 の公開鍵で確かめ、合わない版は使わない**（台の Ed25519 の公開鍵をどこで知るかは実装の最初に確かめる）。試験: 仲間の鍵が読める・他の台が書いた偽の版は捨てる・鍵が変わったら新しい版。陰性: 署名を見ない
2. **4b 預ける**: `ark rec heir set <継ぐ人の鍵> [W 日]` が `self/heir` を書き、K を ark_shamir で n 個に分け、arkc_box_wrap で仲間 i の鍵に包んで p-fs に置く（ブロックは預け先ごと、中身は分け前と版）。仲間 < 3 は断る（§1）。試験: 預け先 i の鍵でだけ開く・k 個で K・H1 を包んだ形で
3. **4c 預け先と継ぐ人**: 預け先は自分宛ての分け前を見つけ ark_heir の custody に `self/rec`・`self/heir` の版を流す（see_*）。継ぐ人の申し出の動詞と、W の後に包み直して返す道。試験は 2 台以上の live（H2〜H4 を時計の差し替えで）
4. **4d 週 1 の分け直し**: SWIM の生存で arkr_need を見て ark_reshare（H5）

どれも hosted だけから（ark_* はベアメタルのビルドに無い＝crown 不変）。各切れは 1 枝・試験先から。

**4a の第 1 切れ（12-13 21:10 の回、feat/ark-pub、監査待ち）＝「Ed25519 の鍵をどこで知るか」の答え**: 調べると、台の番号から Ed25519 の公開鍵を引く仕組みは製品に無い（sign.h は 1 台 1 鍵、信頼は TOFU と人が採る許可リスト＝signing.md §3。lm_self も最初に見た鍵を固定）。だから**記録が自分の Ed25519 の公開鍵を持ち、読む側は台の番号ごとに最初に正しく署名された鍵を固定する（TOFU）**。読む順: 形 → 本文の台の番号が名前と同じ → 本文の鍵で署名 → 固定。新しい seq は ark の鍵を替え、同じか古い seq は捨て、別の鍵は人が `forget` するまで断る（入れ直した台は鍵が変わる＝ssh の known_hosts と同じ）。純粋な関数 ark_pub.c（最初は名前 `arkpub/<台>` に置く前提で書いた。下の「運び方」で変えた）（arkp_make・arkp_accept・arkp_forget、表は 64 台）と試験 run_ark_pub.sh（8 件、試験先 c8827db3 で 8 件赤、陰性 NOSIG・NOPIN・NONODE はそれぞれの 1 件だけ赤）。**限界（TOFU）**: ある台について最初に読まれた方が固定される＝本物より先に `arkpub/<n>` を書いた偽物は、人が forget するまで信じられる。**運び方を変える（同じ回、配線を書く前に見つけた）**: p-fs の名前の表は 1 台 16 個（pfs_dag.h の PFS_REF_MAX）で追い出しが無い（pfs_dag.c の ref_alloc）。region に広がる `arkpub/<台>` を仲間の数だけ受け取ると表が埋まり、**自分の `ark/rec` の新しい版が保存できなくなる**（487 行の ref_alloc が空きを返さない）。だから §8 の 4a の「名前で配る」はやめ、**預けるときに預け先へ直接その記録を求める**（問い「ark の鍵の記録をください」→ 返事は 144 バイトの記録、読む側は arkp_accept で同じ順に確かめる。運ぶ道は第 2 切れで決める: drpc は遠隔でタスクを作る口で荷を運ばない＝kdds の問いか新しい口）。記録の形と TOFU の表（この切れ）はそのまま使う。表は台の中だけのファイル（pfs_dur、`ark.key` の横）に保つ（`self/` の名前も表の 1 枠を使い、ブロックは複製される）。配線（問いと返事・表のファイル・`ark peer` の動詞・2 台の live）は第 2 切れ。他の案: 人が仲間の鍵を 1 台ずつ採る（許可リスト）＝預け先が 3〜5 台要るので重い、region の誰かが署名した名簿＝その誰かが単一の弱点

**4b の前に決めること（12-14 00:45 の回の下読み、コードで確かめた）**: §1 の「記録の鍵 K」はまだ製品に無い。いまの封（ark_rec.c の AKS_REC・AKS_BLK）は版ごとの箱の鍵を **ark.key の公開鍵 1 つにだけ**包み、`vis heir` は内側の頭の旗にすぎない＝継ぐ人が読む道が無い。ark.key そのものを分けると、継ぐ人が `vis self` の記録まで読める（決まり 12 に反する）。**決め（おすすめで進める）: 台ごとに「継ぐ人の鍵」（X25519、`ark.heir.key`、ark.key の横、置き換えは分け直しのときだけ）を 1 組持ち、K＝その秘密鍵**。`vis heir`・`public` の版を書くとき、同じ箱の鍵をこの公開鍵にも包んだ小さな封の塊（AKSH: 版の AKSR の id＋包み）を置き、継ぐ人用の目次（AKHD、継ぐ人の鍵に封じる）で辿れるようにする。AKS_REC の形は変えない＝E3 の試験と昔の写しはそのまま。`vis self` の版には AKSH を作らない＝k 個の分け前を集めても読めない（試験の芯）。分け直し（H5）は新しい継ぐ人の鍵 K′で、その後の版の AKSH だけ K′に包む（昔の AKSH は古い分け前で読める＝§4 の限界と同じ）。4b の前の記録で `vis heir` のものは、本人の端末で ark.key で開いて包み直せる（4b の中の 1 歩）。他の案: AKS_REC に 2 つ目の包みを足す（形が変わり E3 と昔の写しが読めなくなる）、記録ごとに別の K（分け前が記録の数だけ要る）

**4b の切り方と合否（測る前に固定、12-14）**: 4b-1 feat/ark-heir-key＝継ぐ人の鍵と AKSH の鎖（1 台、網なしでよい）。AKSH は継ぐ人の鍵に封じた塊（中身＝前の AKSH・記録の番号・版・その版の AKSR の id・その版の箱の鍵）、鎖の頭は台の中のファイル `ark.heir.head`（継ぐ人へ頭を渡すのは 4c、預け先が分け前と一緒に）。`ark heir key`（公開鍵）・`ark heir restore <頭>`（継ぐ人の鍵だけで読む）。**K1** self・heir・public の 3 記録で鎖は 2 つ（self の分は無い）**K2** ark.key を持たず継ぐ人の鍵の写しと頭だけの新しい台が heir・public の本文の和を A と同じに読み、self の記録は読めない（鎖に無い・AKSR を継ぐ人の鍵で開けない）**K3** AKSH に平文の窓が無い（E3 の走査と同じ）。陰性 `-DARK_HEIR_NC_SELF_TOO`（self の版にも AKSH）→ K1・K2 赤、`-DARK_HEIR_NC_ARK_KEY`（継ぐ人の鍵＝ark.key）→ K2 赤。4b-2＝継ぐ人の鍵の秘密を ark_shamir で分け、`ark peer` で固定した仲間の鍵へ arkc_box_wrap、p-fs に置く（仲間 < 3 は断る）

**4b-1 の実装（12-14、feat/ark-heir-key、監査-289 PASS で local master）**: `ark_rec.c` に `heir_key()`（ark.heir.key を ark.key と同じ作法で 1 回だけ作り、読めない鍵は置き換えない）と `heir_link()`。版を封じるとき vis が self でなければ箱の鍵を残し、AKSR を置いた直後に AKSH（`AKS_HPT`＝前の AKSH・番号・版・AKSR の id・箱の鍵）を継ぐ人の公開鍵へ封じて置き、`ark.heir.head` を進める（`[ark-heir] link no= seq= hid=`）。AKSH が置けなければ書き込みは失敗にする（鎖を黙って欠かさない）。頭が読めないときも鎖を分岐させないよう失敗にする。`ark rec sync` は鎖の塊も告げ直す（`heir-links=`）。動詞: `ark heir key`（`[ark-heir] key <公開鍵>`）・`head`・`restore <頭>`（鎖を辿り、AKSH の箱の鍵で AKSR を開き、番号と版が AKSH と一致するものだけ `[ark-heir] got no= seq= len= sha256= vis=`、最後に `restore done versions=N`）・`tryself <AKSD の id>`（継ぐ人の鍵で ark.key の目次が開けないことを見る、K2 の陰性用）。AKS_REC の形は変えていない。試験 `tests/host/run_ark_heirkey.sh`（CI に本体と陰性 2 つ）

**4a の第 2 切れ（12-14 00:45 の回、feat/ark-pub-carrier、監査-289 PASS で local master）＝運ぶ道**: pmesh に自分のポート 7389 を持つ（`ark_peer.c`、hosted の Linux だけ）。kdds の問いにしなかったのは、hosted の単独トピックが 20 枠中 18 まで名指しで使われているから（kdds.h）。pmesh の bind は 8 枠中 5→6。問い 8 バイト、返事は「APR1＋第 1 切れの 144 バイトの記録」。返す側は ark.key があるときだけ答える（問いで鍵を作らない）、記録は 1 回作って持つ（seq は 1: ark.key は置き換えないので、ark の鍵が変わるのは台を入れ直したとき＝ノードの鍵も変わる＝forget）。署名は sign.h の sign_artifact（秘密鍵を外に出さないので arkp_body を足した）。問う側は**問うた相手から・問いが開いている間だけ**受け、pmesh の送り元を名前として arkp_accept、表は `ark.pins`（pfs_dur、複製しない）にシェルの側で書く。動詞 `ark peer self / ask <台> / list / forget <台>`（台の番号はカーネルの番号＝PKERNEL_NODE_ID−1）。試験 `run_ark_peer.sh`（relay＋3 台）: p1 鍵が相手の self と同じ・p2 2 回目は STALE で表は 1 行・p4 鍵の無い台は答えず鍵も作られない（問いは届いている）・p5 再起動しても表が残る・p3 入れ直した台は forget まで refused。試験先 b271affa で 5 件とも赤、枝で ALL PASS、陰性 -DARKP_NC_NOPIN は p3 だけ赤。**限界**: pmesh の送り元は偽れる（署名と TOFU が守る、第 1 切れの限界と同じ）・返事を待つ間シェルは最長 10 秒止まる・ベアメタル・Windows には無い・広い番号（65 台目から、pmesh は v2 の 1 段だけ）の台では試していない。次は 4b（預ける）

**監査-289（12-14）の注**: 4a 第 2 切れ＝試験先 b271affa で p1〜p5 赤・合流の木で 2 回 ALL PASS・陰性 NOPIN は p3 だけ赤・監査者の壊し（ark_rec_pub_try が ark.key の有無を見ずに ark_key() を呼ぶ）で p4 だけ赤＝「問いで鍵を作らない」に歯がある。限界: 最初の問いへの返事を作るとき、net の側で ark.key を 1 回読み 1 回署名する（その後は持った記録を返す）。4b-1＝試験先 3e17c0e1 で K1〜K3 赤・合流の木で 2 回 ALL PASS・陰性 2 つ狙いどおり・壊し（public の版に鎖を作らない）で K1・K2 赤。run_ark_rec・e3・pub は合流の木で ALL PASS。**4b-2・4c への注**: ark.heir.key と ark.heir.head は台の中だけ（鍵の控え＝ark.key に入らない）＝端末を失って ark.key の控えから戻した台は、次の heir・public の版で新しい継ぐ人の鍵と新しい鎖（prev 0）を作る。古い鎖は古い分け前と、配った頭でだけ読める。4b-2 は「継ぐ人の鍵が替わったら分け直す（H5）」を同じ切れに入れる。ark.heir.key が読めない台は heir・public の版を書けなくなる（置き換えない決まりのため、黙って欠かすより良いが、直す道は人の手）

**4b-2 第 1 切れ（12-14 05:00 の回、feat/ark-depo、監査待ち）＝純粋な部品**: `arch/common/ark_depo.c`。`arkd_make` は継ぐ人の鍵の秘密を ark_shamir で分け（n・k は arkr_plan、使える仲間＝台の番号で 1 つ・鍵が全部 0 でない・番号の小さい順に n 台、3 台未満は断る）、分け前 i を仲間 i の ark の公開鍵へ arkc_box_wrap した塊 AKSS（台の番号・x・k・epoch・継ぐ人の公開鍵＋包み）。`arkd_open` は自分の番号と ark の秘密鍵でだけ開く。`arkd_stale` は預けた継ぐ人の鍵と今の鍵が違えば預け直し（H5）。係数は呼び手（製品は getrandom）、バイトごとに別。試験 `run_ark_depo.sh`（ASan＋UBSan、8 件）: 試験先 81c94d13 で 8 件赤→枝 ALL PASS、陰性 TWO→few・args（args は「2 台で係数 0」を見る＝予想の書き損ね、走らせて直した）・CLEAR→own・plain・ONECOEF→coef（監査-286 の b2 の穴を埋めた）・STALE_NEVER→stale。製品からはまだ呼ばない＝crown 不変。限界: 頭（x・k・番号）は包みの tag に縛られない。次の切れ: 動詞（`ark heir deposit`、ark.pins の仲間から）・p-fs に置く・預けの記録のファイル・継ぐ人の鍵が替わったら預け直し

**4b-2 第 2 切れの合否（作る前に固定、12-14）＝配線 feat/ark-depo-wire（第 1 切れの上）**: 動詞 `ark heir deposit`＝heir_key(1)・`ark.pins` の仲間から arkd_make（係数は getrandom）・AKSS を p-fs に置いて告げる（先頭が AKR でないので複製される）・預けの記録 `ark.heir.depo`（arkd_deposit と塊の id、pfs_dur、複製しない）。`ark heir depo` は stale=0|1。自動の預け直しはしない（仲間が要る＝4d の週 1 で）。試験 run_ark_depo_live.sh（relay＋4 台、A が本人）: **W1** 固定が 2 台なら refused・AKSS 0 個 **W2** 3 台なら n3 k2、B・C・D は試験の動詞（`-DARK_DEPO_TEST_HOOK`）で自分宛ての 1 個だけ開け、継ぐ人の公開鍵が A の `ark heir key` と同じ **W3** 2 台の分け前で A の継ぐ人の公開鍵に戻り、1 台では戻らない **W4** A の ark.heir.key を失った形（消して新しい鍵）で stale=1、預け直しで epoch 2・新しい鍵、古い分け前は古い鍵。陰性 `-DARKD_NC_TWO`→W1、`-DARKD_NC_STALE_NEVER`→W4（作るときに、新しい印を増やさず第 1 切れの部品の陰性をそのまま使う形に直した）

**4b-2 第 2 切れの結果（12-14 05:00 の回、feat/ark-depo-wire、監査待ち）**: 容器で試験先（配線前の木）RED W1〜W4、配線した木 ALL PASS、陰性 TWO は W1 だけ赤・STALE_NEVER は W4 だけ赤。crown aarch64 edf54505・x86 902d7460＝不変。出荷版（フックなし）・boot/linux も通る。走らせて直した 2 つ: (1) シェルの 1 行は約 128 字で、分け前 2 つを 1 行に並べた `join` が切れて usage を出した（W3・W4 赤）→ `ark heir share <x> <hex>` で 1 つずつ積み `join` で合わせる形にした。W4 は W3 より新しい join の行だけを見る（W3 の行も古い鍵を持つため、塗った緑になりえた）(2) TWO で W1 の預けが通ると epoch が進み、epoch=1・2 を決め打ちした W2・W4 まで赤になった → W2 の行の epoch を記録し、W4 はその＋1 を見る。「何も預けない」を見るのは W1 だけ。陰性を見た後に検査の形を変えた（線は動かしていない）。監査では、この形が W1 の歯を弱めていないかを見てほしい。限界: AKSS の複製は「告げた」までで、B・C・D に届いたことは custody が自分の塊を開けることでだけ見ている

**4c 第 1 切れ（12-14 23:00 の回、feat/ark-claim、監査待ち）＝純粋な部品**: `arch/common/ark_claim.c`。`arkd_give`＝預け先が開いた分け前を継ぐ人の X25519 の鍵へ包み直した塊 AKSG（k・x・epoch・heir_pub は見出し、認証されない）、`arkd_take`＝継ぐ人の秘密鍵でだけ開く。`arkd_recover`＝集めた分け前の k 個の組（x が別・主張する k と heir_pub が同じ）を添字のビットの小さい順に試し、**戻した鍵の公開鍵が組の主張する heir_pub と同じときだけ鍵を返す**（監査-290 の注への答え: 見出しの書き換え・嘘の分け前・別の epoch の混ざりは「合う組が無い」で終わり、違う鍵は返らない。k より多く集まれば嘘の 1 台を避けて戻る）。試験 `run_ark_claim.sh`（ASan＋UBSan、7 件）: 試験先 1e900e47 で 7 件赤→ALL PASS、陰性 NOCHECK→bad・forged・mix、FIRSTK→bad・mix（予想どおり）。製品からはまだ呼ばない＝crown 不変。**限界**: heir_pub が本人のものかは見ていない（自分の鍵の分け前を k 個そろえて渡せる偽物は通る）＝次の切れの署名つきの知らせで閉じる

**4c の残りの切り方（同じ回の設計、作る前に固定）**: 調べて分かった穴 2 つ: (1) AKSS の見出しに本人の台の番号が無い＝預け先は誰の分け前か知らない (2) `self/rec`・`self/heir` は台の外から読めない＝預け先は arkh_see_* に流す版を知らない。**決め**: 本人が Ed25519 で署名した「生存の知らせ」AKSL（本人の台・`self/rec` の最大の版・`self/heir` の版・継ぐ人の鍵の並び・W・今の heir_pub・預けの epoch と AKSS の id）を、預けたときと書くたびに `ark peer` の口（7389）で預け先へ直接送る。預け先は ark.pins の本人の Ed25519 で確かめ（固定していなければ捨てる）、AKSS の heir_pub が知らせの heir_pub と同じときだけ預かる（ファイル `ark.custody`、複製しない）→ see_heir・see_rec へ。継ぐ人へは AKSG に最新の AKSL を添え、継ぐ人は本人の Ed25519（指名のときに受け取る）で確かめ、arkd_recover の後に戻した公開鍵を**署名された** heir_pub とも照らす。切れ: 4c-2 AKSL の作りと確かめ（純粋）、4c-3 配線（送る・預かる・申し出の動詞・W の後に AKSG を返す、2 台以上の live で H2〜H4 を時計の差し替えで）。他の案: AKSS に本人の番号を足す（誰の分かは分かるが、生存の版を知る道にならない）

**4c-2（12-14 23:00 の回、feat/ark-life＝feat/ark-claim の上、監査待ち）＝AKSL の純粋な部品**: `arch/common/ark_life.c`。`arkl_make`・`arkl_check`（形→本人の番号→固定した Ed25519 の署名。空きの継ぐ人の枠と詰め物は 0 でなければ形の誤り）・`arkl_keep`（本人ごとの預かりの記録: seq・epoch・heir_pub と ark_heir の custody）・`arkl_take`（seq が前より大きいときだけ取り、see_heir・see_rec へ流す。古い・同じ seq は STALE で何も変えない）・`arkl_holds`（AKSS の見出しの heir_pub と epoch が署名された値と同じときだけ 1）。試験 `run_ark_life.sh`（7 件）: 試験先 dc11b769 で 6 件赤（[arkl-args] は全部 E_ARG を返す空の部品では元から緑）→ALL PASS、陰性 NOSIG→forger・sig、NOSEQ→replay、HOLD_ANY→hold（予想どおり）。crown 不変（Makefile に無い）。限界: 本人の Ed25519 を固定していない預け先は知らせを信じない（固定は 4a の TOFU、最初に答えた者が固定される限界はそのまま）・seq は本人の台の中で増やす（4c-3 で ark.life.seq のファイル）

**4c-3a の合否（作る前に固定、12-14 23:00 の回）＝配線の前半 feat/ark-cust（ark-life の上）**: 本人は `ark heir deposit` の成功の後と `ark heir life` で、預け先ごとに pmesh 7389 で APL1（AKSS の id・本人の Ed25519 の公開鍵＝確かめない名乗り・AKSL）を送る。AKSL の継ぐ人は `ark/heir` の鍵 1 つ（未設定なら送らず `not sent: no heir`）、版は `ark/rec`・`ark/heir` の名前の seq、W は既定 180 日、seq は台の中のファイル `ark.life.seq`。網の受け口は 4 枠の受付箱に写すだけ、預かりのタスクが固定した鍵（ark.pins）で arkl_take → AKSS を取りよせ arkl_holds と arkd_open（自分の ark.key）→ ファイル `ark.custody`（本人 8 人まで、AKSS の塊ごと）。試験 run_ark_cust_live.sh（relay＋4 台）: **C1** 継ぐ人を決めて預けると B・C・D が `[ark-cust] kept owner=0 seq= epoch= x= k=2 heir=` を自分で出す（heir は A の `ark heir key`）**C2** D が A の固定を忘れてから `ark heir life` → D は `refused owner=0: not pinned`、B は seq が進んで kept **C3** 預け直し（epoch+1）で B・C が新しい epoch で kept、再起動しても `ark heir kept` が残る。陰性 `-DARK_CUST_NC_NOPIN`（固定が無ければ名乗りの鍵を信じる）→ C2 赤

**4c-3a の結果（同じ回、feat/ark-cust、監査待ち）**: `arch/common/ark_cust.c`（受付箱 4 枠・預かりのタスク 1 つ・優先度 8）、ark_peer.c の受け口から APL1 を渡し `ark_peer_pin_ed` を足した、ark_rec.c の deposit の後と動詞 `ark heir life`・`kept`。hosted の Makefile に ark_heir・ark_life・ark_cust を足した。容器で同時に 3 つ: 試験先（a661c510＝配線前）C1〜C3 赤、配線 ALL PASS（x 1 2 3・epoch 1・seq 1→2・epoch 2 が再起動後も残る）、陰性 NOPIN は C2 だけ赤。限界: 預かりの判断は「AKSS が届いて開けたとき」だけ記録を進める（届かない間の新しい知らせは生存の版も捨てる）・受付箱が溢れた知らせは数えて捨てる・本人の知らせは預けと `life` のときだけ（書くたびの自動送りは 4c-3b）・時計は time()。次は 4c-3b: 継ぐ人の申し出の動詞・W の後に AKSG を返す・継ぐ人が arkd_recover と署名された heir_pub で照らす

**4c-3b の合否（作る前に固定、同じ回）＝feat/ark-claim-wire（ark-cust の上）**: 継ぐ人の鍵＝継ぐ人の台の ark の公開鍵（`ark peer self`、本人が `ark heir set` に書く）。`ark heir claim <本人> <預け先>` が APO1（本人の番号・自分の ark の公開鍵）を送る。**申し出に署名は付けない**（決め: 返す AKSG はその鍵でしか開かない＝なりすましができるのは待ちの時計を早く始めさせることだけ。§2 の「署名」より弱いことを限界に書く）。預け先のタスクは arkh_offer→arkh_poll で APA1（状態・残りの秒・RELEASE なら AKSG と最新の AKSL の原本）を返す。継ぐ人は本人を固定していれば AKSL を確かめ、AKSG を自分の ark.key で開き、ファイル `ark.claim` に積む。`ark heir recover <本人>` は arkd_recover のあと、戻した公開鍵を**署名された** heir_pub と照らす。試験用の時計 `-DARK_CUST_TEST_CLOCK` の `ark heir clock <日>`。試験 run_ark_claim_live.sh（relay＋5 台、E が継ぐ人）: **R1** W の前の申し出は 3 台とも wait、recover は few **R2** B・C の時計を 180 日進めて申し出直すと 2 つ届き、recover が A の `ark heir key` に戻る **R3** D に申し出たあと A が新しい記録と `life` を出すと、D の時計を 180 日進めて申し出直しても渡さず、待ちが始めから（wait days=180。捨てた後の申し出は新しい申し出＝監査-286 の直し。最初は「dropped のまま」と書いたが ark_heir の約束と違い、コードの前に直した）**R4** 継ぐ人でない台（B）の申し出は refused。陰性は ark_heir の既存の印をそのまま使う（新しい印を増やさない、コードを書く前に直した）: `-DARKH_NC_NO_WAIT`→R1 R3、`-DARKH_NC_NO_NEWER`（新しい版で捨てない）→R3

**4c-3b の結果（同じ回、feat/ark-claim-wire＝ark-cust の上、監査待ち）**: ark_cust.c に APO1・APA1・継ぐ人のファイル `ark.claim`（16 個）、ark_rec.c に `claim`・`recover`・`clock`（試験用）、hosted の Makefile に ark_claim.c。容器で同時に: 試験先（40d52efd）R1〜R4 赤、枝 ALL PASS（2 回目。1 回目は全部赤＝`ark heir claim` が `ark` の動詞の中で ark_rec_pub_try を呼び「使用中」で鍵が無いと言っていた、と recover が分け前 0 個で「本人の知らせが無い」と先に止まっていた、の 2 つを直した）、陰性 NO_WAIT→R1 R3、NO_NEWER→R3。読み直して 1 つ直した: 待ち・拒否のときも本人の AKSL（継ぐ人の鍵の並び・版）を返していた＝誰が問うても見える→渡すときだけ付ける。限界: 申し出は署名なし（なりすましは待ちの時計を早く始めさせられる）・返事は 1 回の pmesh で、失われたら継ぐ人が申し出直す・戻した継ぐ人の鍵は公開鍵を出すだけで、AKSH の鎖を辿る（`ark heir restore`）には頭が要る＝頭の渡し方は次・本人の知らせは書くたびに自動では送らない・時計は time()

**4c-3c の合否（作る前に固定、同じ回）＝feat/ark-heir-read（ark-claim-wire の上）**: AKSL の本文に AKSH の鎖の頭（`ark.heir.head`、無ければ 0）を足す（署名の内側＝預け先や途中で差し替えられない）。継ぐ人の `ark heir recover <本人>` は、鍵が署名された heir_pub と合ったら、確かめた知らせのうち seq の最大のものの頭から、戻した鍵で鎖を辿り `[ark-heir] got no= seq= len= sha256= vis=` と `restore done versions=` を出す（4b-1 の restore と同じ道、鍵だけ差し替え）。単体: [arkl-sig] が頭も往復させる（試験先＝頭を持たない部品で赤）。live の R5: A が預ける前に heir の記録 no=1（vis heir、seq 2）を書き、R2 の recover で E が `got no=1 seq=2 … sha256=` を A の `ark rec sum 1` と同じ値で出し、self の no=0 は出さない。陰性 `-DARK_HEIR_NC_SELF_TOO`（self の版も鎖に入る）→R5 赤

**4c-3c の結果（同じ回、feat/ark-heir-read、監査待ち）**: 単体 [arkl-sig] は頭を持たない部品で赤→ALL PASS（陰性 3 つは変わらず）。live 同時 3 つ: 試験先（fb7e9065＝頭なし）は R5 だけ赤、枝 ALL PASS（E が no=1 seq=2 を A の和と同じ値で読み、no=0 は読まない）、陰性 SELF_TOO は R5 だけ赤（no=0 まで読めた、versions=3）。restore と recover は同じ heir_walk。**これで「預ける→預かる→申し出→W を待つ→戻して照らす→継ぐ人が読む」が hosted の 5 台で一続きに通る**。限界: 頭は本人が `life` か預けを出したときの値＝その後に書いた heir の版は、本人が次の知らせを出すまで継ぐ人の鎖に乗らない（書くたびの自動送りが要る）・戻した鍵は台に保存しない（`recover` のたびに組み直す）

**4c-4（12-15 00:00 の回、feat/ark-life-auto＝ark-heir-read の上、監査待ち）＝書くたびの知らせ**: 記録の版を書き終えたら（put_version の最後）、預けてあれば `ark heir life` と同じ知らせを自分で送る（預けていなければ黙る）。4c-3c の限界「後から書いた heir の版は次の `life` まで鎖に乗らない」を閉じる。live **R6**（作る前に台本の頭に固定）: A が heir の記録 no=3 を書き `life` を出さない → B・C が新しい知らせを自分で預かる・+180 日の後に E の recover が no=3 を A の和で読む。試験先 ec8953f6 は R6 だけ赤（kept=0・no=3 を読まない）、枝 ALL PASS、陰性 `-DARK_LIFE_NC_NO_AUTO` は R6 だけ赤。限界: R6 の「B の待ちが始めから」は試験先でも wait（R3 の手の `life` で既に始め直されている）＝歯は kept と no=3 だけ・書くたびに ark.life.seq の書き込みと n 回の pmesh が増える・継ぐ人の指名を変えたときの送りは 4c-5

**4c-5（同じ回、feat/ark-heir-revoke＝ark-life-auto の上、監査待ち）＝継ぐ人の取り消しが届く**: 4c-4 を作りながら見つけた穴: AKSL も ark_heir も「継ぐ人 0 人」を形の誤りとして断り、`ark heir clear` の後は ark_cust_send が `no heir` で送らない＝預け先は古い並びのまま、本人が書いても生存が届かず、**取り消した継ぐ人が W の後に分け前を受け取れた**（試験先の単体で poll=RELEASE を確認）。直し: 継ぐ人 0 人の self/heir と AKSL を許す（NULL は断るまま）、一度も指名していない台は送らないまま、`ark heir set/clear` も預けてあれば自分で送る。試験（作る前に固定）: 単体 [arkh-h4-none]・[arkl-revoke]、[arkl-form] の「0 人を断る」を外した、live **R7**（`clear` だけで C が新しい知らせを預かり、R6 で渡した E の申し出は refused）。陰性 `-DARK_CUST_NC_CLEAR_SILENT`→R7。ark_heir の既存の陰性 NO_NEWER・NO_KEY・OFFER_VER・HEIR_NOT_NEWER は [arkh-h4-none] も赤（予想どおり）。結果: 単体は試験先 94610517 で 2 件赤（古い部品では取り消した継ぐ人に W 後 RELEASE）→枝 ALL PASS。live は試験先 R7 だけ赤（kept=0、E は refused でなく wait＝渡した後の申し出は新しい申し出として待ち直す。W 後に渡ることは単体でだけ示す）、枝 ALL PASS、陰性 CLEAR_SILENT・NO_AUTO・NO_WAIT・NO_NEWER・SELF_TOO は期待どおり、crown 不変。限界: 既に渡した分け前は取り戻せない（R7 の E は R6 で受け取り済み＝取り消しは次の申し出から）・画面（/ark/heir）の指名と取り消しも同じく送るが live の試験は無い

**4d の切り方（12-15 00:00 の回の設計）**: 分け直しは §3・H5 のとおり**新しい継ぐ人の鍵**で行う。ただ鍵を替えるだけだと、それまでの heir の記録は古い鍵＝古い預け先の分け前でしか読めず、預け先が減ったから分け直すのに古い記録を失う。だから 4d-1＝`ark heir rotate`（本人の台だけ）: 新しい鍵を ark.heir.key に書き、新しい鎖（頭を 0 から）に、各記録の最新版が heir/public ならその版の箱の鍵（AKSR を ark.key で開いて取る）を包み直して繋ぐ。古い版は古い鎖に残る（古い鍵で読める）。4d-2＝週 1 の確かめ（預け先のうち SWIM が ALIVE の数で arkr_need、要るなら rotate → 生きている固定済みの仲間へ deposit、3 台未満なら断って言う）。4d-1 の合否は run_ark_rotate.sh の頭に固定（T1〜T3、陰性 KEEP_KEY→T1 T3・NO_REWRAP→T2（測ると T1 T2。T1 が relinked=1 を見るため＝予想の誤り）。結果: 試験先 2dbb0cc2 は T1・T3 赤（T2 は試験先でも緑＝鍵を替えなければ鎖は続く。T2 の歯は NO_REWRAP）、枝 ALL PASS、陰性は上のとおり。限界: 包み直すのは各記録の最新版だけ（古い版は古い鍵）・rotate の後の預けは古い鍵のまま（4d-2 で deposit とまとめる）

**4d-2（同じ回、feat/ark-heir-recheck＝ark-heir-rotate の上、監査待ち）**: `ark heir check`＝預けの預け先のうち SWIM が ALIVE の数を数え、arkr_need（k+1 未満）なら rotate → 固定済みで ALIVE の仲間だけへ deposit（3 台未満なら断り、古い預けはそのまま）。合否は run_ark_recheck.sh の頭（relay＋6 台、Q1 全員生きていれば何も変えない・Q2 D を kill すると新しい鍵で n=3 k=2 epoch=2 を B C E へ・Q3 継ぐ人 F が新しい鍵を戻し no=1 を読む。陰性 COUNT_PINNED→Q2（測ると Q2 Q3＝古い預けは k=3 で 2 つでは戻らない。予想の誤り）・NO_ROTATE→Q2・DEPO_ALL→Q2 Q3）。結果: 試験先（21e7ae73 のコード＋直した台本）は Q1〜Q3 赤、枝 ALL PASS（D を殺すと alive=3 need=1、新しい鍵で n=3 k=2 epoch=2 を B C E へ、F が新しい鍵を戻し no=1 を読む）、陰性 3 つ期待どおり、rotate・claim・depo・cust の live 緑、crown 不変。1 回目は私の台本の誤り（鍵の行を待たずに古い行を拾った）で赤だった。限界: SWIM の ALIVE だけを数える（揺れで余計に分け直しうる）・週 1 で自分から確かめる時計は次の切れ（4d-3）

**監査-290（12-14）の注**: 第 1 切れ＝試験先 81c94d13 で 8 件赤・合流の木 ALL PASS・陰性 4 つ狙いどおり・監査者の壊し（預け先を番号順に並べない）で [arkd-plan] だけ赤。第 2 切れ＝合流の木 ALL PASS・NC_TWO は W1 だけ・NC_STALE_NEVER は W4 だけ赤・壊し（預け直しで epoch を進めない）で W4 だけ赤。W2 が epoch=1 を見なくなった分の歯は W1（何も預けていない）と W4（+1）が持つ。限界: AKSS の見出し（x・k・預け先の番号・heir_pub）は箱の外で認証されない＝書き換えは復元した鍵を heir_pub と照らす所でしか分からない（4c の受け取りで照らすこと）。見出しの番号と heir_pub は p-fs に平文で複製される

**監査-291（12-15）の注**: 4c・4d の 9 枝（ACL→ARC）は試験と壊しでは PASS、**ただし build_all の src-parity が赤（Android の CMake に ark_heir・ark_life・ark_claim・ark_cust が無い。ark_rec.c・ark_peer.c は .so に入りそれらを呼ぶ＝assembleDebug がリンクできない）→ この回は合流しない。直しは fix/ark-android-cmake（実装側の 1 コミット、次の監査で）**。単体 4 つ（claim・life・heir・depo）と陰性、live の claim R1〜R7・rotate・recheck・cust・heirkey・depo・peer ALL PASS、陰性 CLEAR_SILENT→R7・NO_REWRAP→T1 T2 を取り直し。壊し: rotate で頭を 0 にしない→T2 だけ赤（歯あり）、recover の「署名された heir_pub と照らす」を外す→全部緑（受け取りの照らしと重なる＝live に歯なし、限界）。継ぐ人 0 人を許す形（4c-5）は arkh_offer が key_in で断るので妥当。**限界 2 つ（コードを読んで、測っていない）**: (1) 手で `ark heir rotate` した後、預け直す前に記録を書くと、古い鍵の知らせに新しい鎖の頭が載る（ark_cust_send は ark.heir.head をそのまま読む）＝継ぐ人は古い鍵で新しい頭を開けず 0 件（`check` は rotate と預け直しを続けて行うので起きない）(2) 継ぐ人の ark.claim に古い epoch の分け前が k 個そろっていると、arkd_recover がそれを先に返し、署名された heir_pub と合わず止まる（recover に署名された heir_pub を渡して組を絞ると閉じる）

**監査-292（12-15）の注**: 直し fix/ark-android-cmake（dbfec047、CMake の COMMON_SRC に 4 行だけ）を読み、合流の木で check_parity OK（直す前の CMake に戻すと ark_heir・ark_life・ark_claim・ark_cust の 4 つが DRIFT で FAIL）・build_all を取り直して local master へ。arm64 だけの NDK で time() の宣言は ark_rec.c と同じ。Android の実リンクの証拠は feat/next の gradle のジョブ

**ARK-ROTATE-HEAD（12-17、feat/ark-rotate-head、監査待ち）＝監査-291 の限界 (1) の直し**: 知らせに載せる頭を呼び手（ark_rec.c）が選ぶ形にした（ark_cust_send に head を渡す）。預けの鍵がいまの継ぐ人の鍵なら ark.heir.head、違えば（手で rotate した後、預け直す前）rotate が控えた `ark.heir.dhead`（預けた鍵 32＋その鎖の頭 32、台の中だけ）の頭。控えは「預けの鍵を rotate で手放すとき」だけ書く＝2 回続けて rotate しても最初の控えが残る。分からなければ 0（継ぐ人は何も読まない）。試験 run_ark_claim_live.sh の R8（R6 の後・R7 の前）、陰性 `-DARK_ROT_NC_NEW_HEAD`→R8。限界: rotate の後に書いた版は古い鍵では読めない（H5 のとおり、預け直しで新しい鍵へ）

**4d-3（12-17、feat/ark-heir-weekly＝feat/ark-rotate-head の上、監査待ち）＝週 1 で自分から確かめる**: 預かりのタスク（ark_cust.c、優先度 8）が 1 分ごと（試験用の時計の版は 2 秒ごと）に `ark_rec_tick` を呼び、最後の確かめ（打ったものも自分のものも、`ark.heir.ckat` に時刻、台の中だけ）から 7 日たっていれば `ark heir check` と同じ道を走らせる。預けが無ければ何もしない。卓やページが記録を使っている間は飛ばす（次の 1 分で）。起動から 10 分は確かめない（SWIM が仲間を見つける前だと要らない分け直しになる）。試験 run_ark_recheck.sh の Q4（A の時計 +6 日では何も出ず、+1 日＝7 日で自分から確かめる）、陰性 `-DARK_WK_NC_EVERY`（毎回確かめる）→Q4。限界: 10 分の待ちと再起動の直後は試験していない・生きている仲間が 3 台未満で断ったときも次は 7 日後・SWIM の ALIVE だけを数えるので、その瞬間の揺れで要らない分け直しが人の見ていない所で起きうる（4d-2 の限界と同じ）
