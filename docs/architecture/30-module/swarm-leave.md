# S1: 外した端末に群れのものが残らない（設計）
<!-- vmodel rung: PARTIAL -->
<!-- vmodel certs: [swarm-leave] -->

2026-11-15 10:00 の回（ROADMAP 0-14 S1、#43 の 3）。試験を先に書き（bbe28579、master で全部赤）、同じ回で実装した（§5、監査待ち）。hosted だけ（ベアは保存先が無い）。

## 1. いま残るもの（master c02cae26 を読んだ）

`$PKERNEL_PFS_DIR` の下に: 塊（名前＝sha256、他人の記録・重みの欠片・入れたコードの単位）、`refs.tab`、`mind.rw`（心の重み＝合体した後は他人の分を含む）、`ns1_student.bin`、`swarm-stop.st`、`node_seed`、`ark.key`。ARK の像（`PKERNEL_ARK_IMG`）にも塊。

**芯の穴**: ディスクには塊の origin が無い。読み戻し（pfs_block.c 569 行）は全部 `PFS_ORIGIN_SELF`＝**再起動すると他人の塊が自分のものになる**（自分の名で告知し直す）。これを直さないと「他人の物だけ消す」ができない。

## 2. 決めたこと

1. **origin を残す**: 塊の横に `<id>.org`（2 B LE の pk_node_t、一時→fsync→rename）。読み戻しで使う。無い塊は「分からない」。**自分の塊は番号でなく 0xFF（self）で書く**＝番号が後で変わっても（node_seed の作り直し・N2c の引き直し）自分の原本が他人にならない
2. **`leave`（コンソールだけ）**: ① 手元の止まり（S2 の `stop now`）② origin が自分でない塊を消す ③ `mind.rw`・`ns1_student.bin` を消す（合体した重みは群れの分を分けられない。次の起動はふだんの事前学習から）④ 印 `swarm-left.st` を fsync＝再起動しても網に出ない。`join` で印を消すまで
3. **自分の原本は消さない**（決まり 11）。origin が自分の塊・`ark.key`・`node_seed` は残す。**分からない塊は消さずに `left-unknown/` へ移し、数を言う**（この変更より前の塊。消すかは持ち主が決める）
4. 出力: `[leave] foreign F weights W unknown U kept K`、`pfs origins` は `[pfs] origins self S foreign F unknown U`
5. 試験のビルド `-DSWARM_LEAVE_TEST` に `leave seed self|<origin>`（その origin で 1 塊を入れ、`[leave] seed id=<64 hex> origin=self|<n>`）。`pfs origins` の self は 0xFF と自分の番号の両方
6. `join` は印と、`leave` が掛けた手元の止まりを解く。網に出るのは次の起動から

## 3. 合否と陰性（作る前に固定）`tests/host/run_swarm_leave.sh`

- **L1** 自分の塊 1・他人（origin 7・300）2 を入れて `leave`→foreign 2。再起動後 `pfs origins` が self 1 foreign 0、自分の塊は同じバイト
- **L2** `leave` の後 mind.rw・ns1_student.bin が無い
- **L3** 印のあるまま `PKERNEL_RELAY` を指して再起動すると、`[leave] left` が出て `[net] transport = ` の行が 0。`join` の後の再起動では出る
- **L4**（前提）`leave` なしで再起動しても他人の塊は foreign 2（master では 0＝赤）
- **L5** `.org` を消した塊は unknown 1 で `left-unknown/` に 1 つ、消えない
- 陰性: `-DS1_NC_LEAVE_KEEP_FOREIGN`（L1 赤）・`-DS1_NC_ORIGIN_VOLATILE`（L4 赤）・`-DS1_NC_LEAVE_NO_FLAG`（L3 赤）

## 4. 限界・まだ

- ARK の像の塊は origin を持たない＝第 1 版は平らな保存先だけ。ARK は次の切れ（像の中に origin の表）
- 他の端末に複製された自分の記録は消せない（頼むのは S2 の道か、別の項目）
- 入れたコードが走っている間に `leave` したときの扱い（再起動を求めるだけ）。genome・selfc の取り込みが塊の外に残るかは実装の回で読む

## 5. 実装（2026-11-15 10:00 の回、feat/s1-leave、監査待ち）

- `arch/common/swarm_leave.c`（hosted のビルドだけに入る。Makefile 3 つと Android の CMake）、pfs_durable.c に `.org` の読み書き・脇へ移す・名前と origin を回す、pfs_block.c の hosted の部分で `.org` を書き（自分は 0xFF）・読み戻しで使い・drop で消す。usermain（x86_64・aarch64）に `leave`・`join`・`pfs origins` と cmd_net の門
- `leave` の後、この起動のうちは pfs_dur_write が mind.rw・ns1_student.bin を書かない（RAM の重みの書き戻しを止める）。**この守りを見る試験は無い**: L2 の赤 3 回はどれも `join` の後の起動で生まれた赤子が自分の重みを保存したもので、試験の見る時点の誤りだった（daaf3a62 で直した。d7611766 の「書き込みが leave と競う」という読みは誤り）
- 測り（容器、x86_64）: 素 L1〜L5 緑、陰性 3 つはそれぞれ狙いの項目が赤、crown（ベア x86・aarch64 の .text・.rodata）は master と全バイト同じ、hosted の警告 57＝master と同じ

## 6. 監査-181（2026-11-15 12:30 の回、実装していない回）: **FAIL（実装側へ戻す）**

再現（容器）: 先端 7c473d32 ALL PASS、試験だけの bbe28579 は全部赤、陰性 3 つとも狙いが赤。[n2-mix] XP+XQ ALL PASS、protect test・pfs flattest・run_knowledge_survival.sh も緑（origin を読み戻すようにした影響は見えない）。

1. **戻す理由: `leave` の後に届いた他人の塊が、外れた後の起動に残る。** `leave`→`leave seed 300`（網の受け pfs_repl.c 710 行と同じ pfs_put_origin）→再起動で `[pfs] origins self 0 foreign 1`、ファイルも残る。網の受けは止まり（stop）を見ない＝`leave` から再起動までの間に仲間の押しや want の答えが来ると、群れの物が残る。おすすめの直し: 印（swarm-left.st）のある起動で、他人の塊をもう一度消す（`leave` の途中で落ちた時も救える）。あわせて印のある間は pfs_put_origin が他人の塊を保存しない。試験 L6: 上の手順で foreign 0
2. **試験の穴（直しと一緒に）**: 自分の塊を 0xFF でなく番号で書く壊し（pfs_block.c の三項を外す）で L1〜L5 が全部緑。だがその壊しでは、網のある起動で `pfs put` した自分の記録が、網のない起動の `leave` で**消える**（drpc_my_node が 0xFF のため番号 1 が他人に見える）。素では残る（.org=ff00、番号 1→2 でも残る）。L1 の自分の塊を `pfs put`（網あり）で作る形にすれば赤になる
3. 限界（直さなくてよいが書く）: pfs_dur_foreach_origin は 4096 個で黙って打ち切る。固定の失敗の後の書き直し（pfs_block.c 240 行）は .org を書かない＝分からない塊として脇へ（安全側）

## 7. 直し（2026-11-15 14:00 の回、実装者。監査は別の回）

試験を先に（fe3c18eb）: **L6a** `leave`→同じ起動で `leave seed 300`→`[leave] seed: refused`・foreign 0。**L6b** 他人の塊をディスクに置いたまま印だけ置いて起動→`[leave] left at start: foreign 1 removed`・ファイルと .org が無い。**L1** に網ありの `pfs put` の自分の記録（drpc_my_node＝1）が網なしの `leave` の後も残る、を足した。陰性: `S1_NC_SELF_BY_NUMBER`（三項を外す、L1）・`S1_NC_LEFT_ACCEPTS`（L6a）・`S1_NC_LEFT_NO_SWEEP`（L6b）。

直し（f0cad325）:
1. pfs_put_origin（hosted だけ）: 印のある間、origin が自分でない塊は `PFS_E_LEFT`（-6）で断る。重複（もう持っている）はこれまでどおり OK。ディスクからの読み戻しは断らない（下の掃除が消す）。網の受け（pfs_repl.c 710 行）は断りを数えて 32 回に 1 行言い、hold-ack を出さない＝持っていると言わない
2. `leave` は止まりの直後に断りを入れ、**印を消す前に置く**（途中で落ちても次の起動の掃除が終わらせる）
3. 起動（pfs_durable_restore・swarm_stop_restore の後、網の前）に `swarm_leave_restore`: 印があれば断りを入れ、表とファイルから他人の塊を消し直す。重みのファイルはここでは消さない（印の後の赤子の自分の重みは群れのものではない）
4. L3 の grep を `[leave] left: `（cmd_net の行）に絞った（起動の行も `[leave] left` で始まるため）

測り（容器、x86_64）: fe3c18eb（試験だけ）は素で L6a・L6b だけ赤（L1 は今の三項があるので緑、SELF_BY_NUMBER はまだ無いので「赤にならない」と出る）。f0cad325 は素 ALL PASS、陰性 6 つとも狙いが赤（KEEP_FOREIGN は L6b も、SELF_BY_NUMBER は L4 も赤＝同じ道を使うため）。網ありの put は `[net] transport = relay (node 1)` の起動で入った。crown（ベア x86・aarch64 の .text・.rodata）は c02cae26 と全バイト同じ（cd490552・4dfac3f4・996ad069・8e35fac0）、hosted の警告 57、Linux aarch64 hosted もビルド OK。

限界: 断るのは電文の origin の申告で決まる（他人が自分の番号を名乗れば通る＝N2c の鍵の話）。断りの 1 行（pfs_repl）と、起動の掃除で refs.tab が指す塊が消えることは試験していない。

## 8. 監査-182（2026-11-15 18:00 の回、実装者ではない。限界つき PASS）

再現（容器、x86_64）: 先端 6891bdec は ALL PASS（陰性 6 つとも狙いが赤）、試験だけの fe3c18eb は素で L6a・L6b だけ赤＝実装者どおり。crown（ベア x86・aarch64 の .text・.rodata）は合わせた木 60a4f324 と master 6e3646c2 で全バイト同じ（cd490552・4dfac3f4・996ad069・8e35fac0）。

読み: 網の受け（pfs_repl.c 710 行）は PFS_E_LEFT で「DROP block (store refused rc=6)」と言い hold-ack を出さない。断りは重複の確かめの後＝`leave` の断りと掃除の間に同じ塊がもう一度来ると OK を返すが、その塊は直後の掃除で消える。断りを通った put が掃除の後に入る競争も、印が先にあるので次の起動の掃除が消す（印を先に置いた効き）。

私の壊し B1（起動の `swarm_leave_restore` が断りを入れ直さない）: 印のある起動の後の `leave seed 300` が通り foreign 1 になるのに、**試験一式は ALL PASS**（試験の穴、test-holes H28）。効きは小さい: 印のある起動は網に出ないので、他人の塊が来る道は試験の seed しか無い。

限界（加えて）: 網の受けの断りは読んだだけ（2 ノードでの [live] は無い）。refs.tab の名前は `leave` でも消えず、消えた塊を指しうる。

## 8. 台の中だけの方舟のファイル（2026-12-27、監査-336 限界つき PASS）

`leave` は塊と重みだけを消し、方舟の仕組みが台の中だけに書くファイルは残していた（読みで見つけ、試験で赤を見た）。

- **消す（他人のために預かっている物）**: `ark.custody`（他人の鍵の分け前）・`ark.posts`（他人の道しるべ）・`ark.toks`（他人の印）・`ark.moved`（他人の前の台の鍵）。後ろの 3 つは K1・K2 の枝の物で、無ければ何もしない。一覧は swarm_leave.c の `SL_OTHERS` の 1 か所
- **残す（持ち主の物）**: `ark.key`・継ぐ人の鍵と鎖（`ark.heir.*`）・`ark.claim`（この人が継ぐ人として受け取った分け前）・`ark.sign`・`ark.back`・宛先帳（`ark.pins`・`ark.names`、自分の手で固定した公開鍵と付けた呼び名）
- `leave` から再起動までに知らせが来ても、この 4 つは書かれない（pfs_durable.c の `pfs_dur_refuse`）。印のある起動でも消し直す
- 合否（直す前に固定）: **L7a** `leave` で 4 つが消え、持ち主の物は残る **L7b** 印だけ置いた起動で消える **L7c** `leave` の後、同じ起動で書けない。陰性 `-DS1_NC_LEAVE_KEEP_ARK`→3 つとも赤
- 限界: 預けた本人には「外れた」と言わない（本人の端末が週 1 で預け先を数えた時に気づく）・CI の試験は書く口を直に叩くだけ（監査-336 は 4 台の [live] で、相手が知らせ続けても 3 つが戻らないことを 1 度確かめた。`ark.moved` は見ていない）
- 限界（監査-336 が測った、前からある穴）: 網から来た授業の文（`ns1_replay.bin`・`ns1_corpus.bin`）と `mind.fq`・`mind.mc`・`mind.mf` は `leave` でも残り、授業は次の起動で読み戻される（LEAVE-NET-LESSONS）・書きかけで電源が落ちた `ark.custody.tmp` などの `*.tmp` も残る（LEAVE-TMP）・`leave` の後に再起動なしで `join` すると、この 4 つは再起動まで書かれない
