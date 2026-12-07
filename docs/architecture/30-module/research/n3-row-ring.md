# N3 第 4 段: pk_node_row を「全番号が R 行を取る」形へ（設計、2026-11-26）

n3-fleet-tables.md §3 の続き。この文書と試験先だけで、製品のコードはまだ同じ。

## 1. いまの形（master 69403bdf、容器）

hosted の `DNODE_ROWS`＝DNODE_MAX＋32。行 0..63 は番号そのもの、広い番号だけが 32 行の 1 つを取り一生持つ。これで引く表が DNODE_MAX で伸びる: 64→1024 で r3_incontext +104,636 B（mw_ann_man・keep・mq_ask_state ほか 10 本）、protect +7,680（objs の holders）、pfs_repl +11,520（last_*_seq）、region +2,814（member・super_capable・teacher_capable）。drpc は伸びない。r3 には番号で引く表 3 本（mq_ver_drop_seen・mt_ver_drop_seen・mhi_bad）も残る。引く所は 103（r3 51・region 23・pfs_repl 22・protect 7）。8 ビットの値を艦隊と比べる所が 20（drpc 4・r3 5・region 10・protect 1、hosted でコンパイルされる行を -Wtype-limits で）＝256 台以上で終わらないループといつも真の検査（region は 256 で member_cnt・coord が消える）。

## 2. 作る形（hosted だけ）

- 行の数 `PK_NODE_ROWS`（既定 96、DNODE_MAX に依らない、255 以下）。`DNODE_ROWS`＝PK_NODE_ROWS
- **狭い番号も行を取る**（番号＝行をやめる）。引きは nodemap.h のハッシュ
- 行ごとに最後に触った時刻（pk_node_row・_find が更新）
- 表の持ち主は「行 r を空ける関数」を登録する（`pk_node_row_on_reuse`）。行を渡す前に全員を呼ぶ
- 番号で引く 3 本は行へ、8 ビットの比べ 20 か所は INT か行の上のループへ
- ベアは今のマクロのまま（番号＝行）＝crown 全バイト同じを狙う。動いたら判断待ち

## 3. 分かれ道（決めた）: 満杯なら「十分古い行だけ渡し、無ければ断って数える」

渡せるのは、最後に触ってから `PK_ROW_IDLE_MS`（既定 300 s）以上、かつ SWIM の枠を持たない番号の行。その中で一番古いもの。

- 断るだけ（今）だと、入れ替わる群れで長く生きる台は、一生で R 個の番号を見たあと新しい仲間を全部断る＝台数でなく時間で壊れる
- いつでも一番古い行を渡すと、①タスクが握る行番号が別の番号に渡る（監査-227 の限界の形）②重複の見張り（last_*_seq など）が消え古い再送を 1 回受ける。古さの線で両方を止まった番号に限る
- 採らない案: 表ごとの世代番号（103 か所に検査）

## 4. 合否（作る前に固定、2026-11-26）

- **R1** `tests/unbounded/row_coupling.sh`: 5 物の data+bss が 64/256/1024 で同じ、かつ大きさの変わる記号 0。master 赤（4/5）
- **R2** 同じ台本: 8 ビットの比べの警告 0。master 赤（20）
- **R3** 陰性 `N3R_NC=1`（region.o に [DNODE_MAX]）で R1 赤、`N3R_NC=2`（UB のループの .c）で R2 赤。master では n3r_nc_fleet が出る・R2 が 21。緑の土台での赤は実装の回で
- **R4** `nodes rows` の自己試験: 狭い番号も行を取る／R 個で満杯・全部新しければ断って数える／古くした行（試験の口で時刻を進める）は渡され、空ける関数が全員呼ばれる／SWIM の枠を持つ番号の行は渡さない。陰性 `-DN3R_NC_NO_CLEAR`・`-DN3R_NC_NO_IDLE` がそれぞれ赤
- **R5** 既定 96 行: crown 2 つ全バイト同じ、自己試験の PASS 行が master と同じ、run_n3_swim_cap・run_n2c_wide・build_all 緑
- **R6** 生きた腕: 12 台を `-DPK_NODE_ROWS=8` で。どの台も落ちず、断りの数を 1 行で出す

## 5. 順番

4a（小さい）: 8 ビットの比べ 20 か所と番号の表 3 本＝R2 緑、行の取り方は同じ、crown 同じ → 監査。4b: 行の輪（R1・R4〜R6）→ 監査。限界: 静的データだけ、103 は宣言を含む grep の数。

## 6. 監査-238 の注（2026-11-26、設計 PASS）

- R1 はスタックを見ない。region.c:352 `others[DNODE_ROWS]`・465 `mbr/cap[DNODE_MAX]` も艦隊で伸びる（今の 1024 では UB のループで消され -fstack-usage が測れない）＝4a の後に測る
- `PK_NODE_ROWS >= SWIM_PEERS` を _Static_assert に（SWIM_PEERS は -D で変わる。下回ると枠を持つ番号だけで満ち、渡せる行が無い）
- 行番号を握ったまま待つタスクは、待ちの後に _find で取り直す（300 s を越える待ちで行が渡る）。R4 に 1 項目
- R2 は UB<300 も拾う、UH は拾わない（今は害なし）

## 7. 4a（11-26 19:05 の回、枝 feat/n3-row-4a、監査待ち）

- 20 か所のループと protect の holder_count を pk_node_t に（hosted 16 ビット、ベアは unsigned char＝同じ型）。r3 の 3 本は DNODE_ROWS の大きさで `r3_once`（pk_node_row_find、行の無い送り手は毎回出す）。行の取り方は同じ
- R2 緑（master 20）、NC2 で R2 赤 1、R1 は赤のまま（4b の仕事）。crown 2 つ全バイト同じ・bare の警告 48・76・hosted 57＝master と同じ。r3_once は hosted だけ（bare でも関数にすると aarch64 −36 B・x86 +16 B 動いた＝bare の 4 か所は元の文）
- §6 ① スタック（-fstack-usage、hosted -O1）: 64/256/1024 で region_supernode_test 320/1,088/4,160 B・region_size_narrow 240/624/2,160 B（master は 256 以上でループが潰れ 16 B と出る）＝4b で行へ
- 限界: supernode_select・teacher_select は UB で返し 0xFF が「無し」＝番号 255 以上の当選は切れる（今は 64 台、4b で）
- 監査-239（限界つき PASS、master へ）: R2 master 20→0・NC2 1・私の壊し（mw_publish_weights を U1 に戻す）で R2 赤 1（r3_incontext.c:6478）、crown 同じ。限界: 「送り手ごとに 1 回」の表示はどの試験も読まない（前から）。**4b への注**: 今は行を渡さないので表は正しいが、4b で行を渡すときは持ち主の「空ける関数」で r3 の 3 本の表のその行も 0 に戻す（でないと次の持ち主の最初の不一致が出ない）

## 8. 4b の最初の切れ（11-29 17:10 の回、枝 feat/n3-row-4b1、監査待ち）

- 持ち主が「行 r を空ける関数」を登録する口（pk_node_row_on_reuse、最大 8、同じ関数は 1 つ）と、全員を呼ぶ pk_node_row_reuse_clear（drpc.c、hosted）。r3 は mind_net_open で登録し、mhi_bad・mq_ver_drop_seen・mt_ver_drop_seen のその行を 0 に（§7 の注）。**行はまだ渡さない**（§3 の渡し方は次の切れ）＝今は自己試験だけが呼ぶ
- 試験 tests/unbounded/run_n3_rowclear.sh（`nodes rows` に口の決まり 3 つ、`nodes rowclr`）: master で rowclr 赤、実装 ALL PASS 2/2、陰性 N3R_NC_NO_CLEAR で両方赤・N3R_NC_R3_KEEP で rowclr だけ赤。crown 2 つ全バイト同じ、R1 は 4/5 赤のまま（変わらず）
- 限界: rowclr は最後の行 1 つだけを見る。protect・region・pfs_repl の表はまだ登録していない（行を渡す切れで一緒に）

## 9. 4b の 2 切れ目（11-29 20:05 の回、枝 feat/n3-row-4b2、監査待ち）

- protect が口に登録（protect_init、hosted）: 行 r を渡す前に、全部の保護単位の holders[r] を 0 にし holder_count を 1 減らす（次の持ち主はまだ持っていると告げていない）。`nodes rowclr` は r3 の後に protect の自己試験＝空きの枠に試験の単位（行 r と r-1 を持つ、数 2）→ r の口 → r-1 だけ・数 1。生きた単位の行 r は戻す、間に切替えなし
- 試験 run_n3_rowclear.sh に protect: master（4b1）で protect だけ赤、実装 ALL PASS 2/2。陰性 N3R_NC_PROTECT_KEEP（数を減らさない）で protect だけ赤、NO_CLEAR で 3 つとも赤、R3_KEEP で rowclr だけ赤。crown 2 つ全バイト同じ・警告 48/76/57。R1 FAIL 4/5（変わらず）・R2 PASS
- 限界: 行はまだ渡さない。`nodes rowclr` は r3 の自己試験の口の呼び出しで、protect の本物の単位の最後の行も本当に消す（試験の命令だけ、その行を使うのは広い番号 32 個目）。残る表は region・pfs_repl

## 10. 4b の 3 切れ目（同じ回、同じ枝、監査待ち）

- pfs_repl が口に登録（pfs_repl_init、hosted）: 行 r の last_ann_seq・last_want_seq・last_sync_seq を 0 に（次の持ち主の最初の ANNOUNCE・WANT・SYNC を受ける。前の持ち主の遅れた再送を 1 回受けうるのは §3 のとおり）。`nodes rowclr` は protect の後に pfs の自己試験
- 2 切れ目の木で pfs だけ赤、実装 ALL PASS 2/2。陰性 N3R_NC_PFS_KEEP（last_sync_seq を残す）で pfs だけ赤、NO_CLEAR で 4 つとも赤、R3_KEEP・PROTECT_KEEP はそれぞれ自分だけ赤。crown 2 つ全バイト同じ・警告 48/76/57。R1 FAIL 4/5・R2 PASS（変わらず）
- 限界: 自己試験どうしが口を全部呼ぶので、r3・protect の試験も pfs の本物の最後の行の印を消す（§9 と同じ形）。残る表は region

## 11. 4b の 4 切れ目（同じ回、同じ枝、監査待ち）

- region が口に登録（region_rows_init、linux の usermain 2 つが pfs_repl_init の後に呼ぶ、hosted）: 行 r の member・super_capable・teacher_capable を 0 に（member なら member_cnt を 1 減らす。coord は次の region_recompute が作り直す）＝次の持ち主が前の番号の「supernode になれる」「先生になれる」を受け継がない。`nodes rowclr` の最後に region の自己試験（切替えなし）
- 3 切れ目の木で region だけ赤、実装 ALL PASS 2/2。陰性 N3R_NC_REGION_KEEP（teacher_capable を残す）で region だけ赤、NO_CLEAR で 5 つとも赤、ほかの 3 つは自分だけ赤。crown 2 つ全バイト同じ・警告 48/76/57。R1 FAIL 4/5・R2 PASS
- これで §1 の持ち主（r3・protect・pfs_repl・region）の表が全部口に乗った。次は §3 の渡し方（行ごとの最後に触った時刻、PK_ROW_IDLE_MS、SWIM の枠を持つ番号は渡さない）＝R4・R6。限界: Windows の usermain は region_rows_init を呼ばない（行を渡す切れで一緒に）

## 12. 4b の 5 切れ目＝§3 の渡し方（11-30 19:05 の回、枝 feat/n3-row-give、監査待ち）

- 広い番号の 32 行（DNODE_WIDE_ROWS）が満ちたら、最後に触って（pk_node_row・_find）から PK_ROW_IDLE_MS（300 s）以上の行のうち一番古いものを新しい番号へ。口の関数を先に全部呼ぶ。SWIM の枠（狭い枠か wide の表）を持つ番号と自分の番号の行は渡さない。無ければ今までどおり断って数える。渡した数は pk_node_row_given
- 試験 run_n3_rowclear.sh の give（`nodes rowgive`、時計を row_skew で進め、枠は row_pin で代える）: 前の木で give だけ赤。陰性 -DN3R_NC_NO_IDLE（新しくても渡す）で give 赤。`nodes rows` は試験の間 row_freeze で渡さない（生きた行を試験の番号へ渡さないため）
- 限界: 狭い番号はまだ番号＝行（§2 の「狭い番号も行を取る」は次の切れ）。swim_holds_slot の本物の答えは試験で動かしていない（row_pin）。生きた腕 R6 は未。Windows の usermain は前のまま
- 監査-251 の FAIL の直し（11-30 22:00 の回）: ① r3 は行ごとの表をあと 7 本持っていた（mq_ask_state・mt_last_seq・mw_ann_epoch/man/have・mw_peer_epoch/folded）。渡すと新しい番号が前の番号の seq や合体の epoch を継ぎ、最初の教えを「繰り返し」、合体を「古い」として捨てる。r3_row_clear で 7 本とも 0 に、陰性 -DN3R_NC_R3_KEEP2 で rowclr 赤 ② give の試験は 32 行を同じミリ秒に埋めていた＝同点で最初の行が選ばれ、「一番新しい行を渡す」壊しが通った。行ごとに 1 秒ずつ違う時刻で、索引の順でない順（一番古い空きは行 9、最初の空き 3・一番新しい 31 とは違う）に埋める形に

## 13. 4b の 6 切れ目＝狭い番号も行で引く（12-06 04:00 の回、枝 feat/n3-row-shift、監査待ち）

- §2 の「狭い番号も行を取る」は、持ち主が 1 か所でも `table[id]` と番号で引くと別の番号の行を読み書きする。先に全員を行で引く形にそろえ、最後に写像を替える。見つけ方: 試験用ビルド `-DN3R_ROW_SHIFT=k`（drpc.c の 3 関数だけ、狭い番号 n を行 (n+k) % DNODE_MAX へ。出荷のビルドは定義しない＝同じ）
- 最初の持ち主は region.c: region_recompute の狭いループ（member[n]）、supernode_select・teacher_select（番号で走査）を行に。選びは行を走査して一番小さい**番号**、狭い番号だけ（前と同じ）。region test の合成の表も hosted は行で引く（ベアは同じ式）。region_print に `[region] supernode=`（hosted）
- 試験 tests/unbounded/run_n3_rowshift.sh（中継＋狭い 3 台、2・3 が PKERNEL_SUPERNODE=1）: 全員の members が node0 node1 node2・size=3・supernode=node1。陰性 -DN3R_NC_REGION_IDX（狭いループを番号で）
- 結果（容器、同時に）: SHIFT=5 で直す前の region は M・P 全部赤 2/2（顔ぶれが node59〜61 に）、直し 4/4 ALL PASS、陰性 IDX（M）・SELIDX（P2）赤 2/2、既定ビルド 4/4、crown 同じ・警告 57。途中で P1 が master でも 2/4 赤＝別の不具合 SUPER-CAP-RACE（台帳、fix/super-cap-race）。P はそれが入るまで能力を持つ node 2 でだけ厳密。SCR が master に入った後（監査-256）、全員厳密に戻した（12-06 07:15 の回、枝 test/n3-rowshift-strict）
- 次の持ち主の下読み: pfs_repl は hosted の製品の道は全部行で引く（番号で引くのはベアの #else と自己試験 kdds-ann・pfwide の保存の所）。protect は narrow の push のループ（protect.c の `holders[n]`）が番号で引く＝SHIFT では持っている台にも余分に push するだけで複製数は変わらない＝見分けるには push の数が要る。r3 は grep の下読みでは hosted は行で引く（MQ_ASK_AT・mt_org_takes・mw の o は pk_node_row）、番号で引く所はベアの #else（mq の want の受け・mt_last_seq[org]・mw の gc）だけ＝確かめは次の切れ。全員が通ったら写像をハッシュへ・DNODE_ROWS を PK_NODE_ROWS へ（R1）。`nodes rows` の自己試験は SHIFT では赤（行 0 が番号 0 を見る）＝写像の決まりなので SHIFT の腕では見ない

## 14. 4b の 7 切れ目＝protect の狭い push（12-06 07:15 の回、枝 feat/n3-row-push、監査待ち）

- protect の駆動の狭いループは「もう持っている台か」を `holders[n]`（番号）で見ていた。holders は行で書く（protect_note_holder）ので、SHIFT では持っている台にも push し続け、別の番号の行が立つと持っていない台を飛ばす。hosted だけ `protect_is_holder`（pk_node_row_find で行を引く）に。ベアは `holders[n]` のまま（crown）
- 試験は push の数を数える代わりに、ループが聞く関数そのものを自己試験 `nodes rowpush` で見る（Y が持つ→飛ばす・Z は持たない→飛ばさない・別の番号 W の行が Z と同じ数→飛ばさない）。台本 tests/unbounded/run_n3_rowpush.sh（1 台）。陰性 -DN3R_NC_PROTECT_PUSHIDX
- 限界: ループが本当にこの関数を通るかは読みでしか見ていない（生きた push の数は数えていない）
- 監査-257（12-06）限界つき PASS: 素・SHIFT=5・SHIFT=62 各 2/2 緑、陰性と壊し noskip・rowisid（行を番号のまま）は赤 2/2。**壊し loopidx（ループの呼びを holders[n] に戻す）は SHIFT=5 で緑 2/2＝上の限界の実測**。次の切れ: 宛先ごとの push の数を数え、生きた 2 台（SHIFT=5）で持っている台への push が止まることを見る試験

## 15. 限界①の穴＝ループそのものを試験で回す（12-06 20:00 の回、枝 test/n3-rowpush-loop、監査待ち）

- 生きた 2 台では、持っている台に届けば数が R に届いて駆動そのものが止まる＝余分な push は 1 tick ほどしか出ず、決まって赤にするには R を仲間より大きく保つ仕掛けが要る。代わりに hosted の狭いループを `protect_push_narrow`（自分・行で聞く持ち主・ok＝生死と地域・push を引数に）へ切り出し、`nodes rowpush` が「全員 ok・数える push」でその関数を回す: 持ち主と自分へ 0、Z と他の全員へ 1、合計は全員−2、別の番号 W も持つときも Z へ 1・W へ 0
- 結果（容器 /build/rpl/go2.txt・go3.txt、b6cfe8ee と a4c56bcf、各 2 回。a4c56bcf は試験の数えを [DNODE_MAX] の表なしに＝row_coupling の protect は 64/256/1024 で master＋32 B ずつ、新しく伸びる記号なし）: 素・SHIFT=5・SHIFT=62 PASS、陰性 PUSHIDX 赤、**壊し loopidx（切り出した関数の中を holders[n]）は SHIFT=5 で赤**（持ち主へ push・W の行で Z を飛ばす・W へ push）、壊し noskip・noself（自分を飛ばさない）は素でも赤、run_n3_rowclear PASS。生きた samples/27 は素・SHIFT=5 とも PASS（d8f5506d、駆動の道は同じ）。crown aarch64 edf54505・x86 902d7460 同じ、hosted 警告 57
- 残る限界: protect_tick がこの関数を呼ばずに番号のループを書き直すと試験は見ない（壊し nocall は SHIFT=5 で緑 2/2）。loopidx は素のビルドでは緑（行＝番号、CI の SHIFT=5 の腕が見る）。ベアは前のままの番号のループ

## 16. 写像をハッシュへ＝R1 を緑にする道筋（設計、12-06 20:00 の回）

R1（5 物の data+bss が 64/256/1024 で同じ）が赤なのは、hosted の DNODE_ROWS が DNODE_MAX＋32 だから（狭い番号の行が番号そのもの）。道筋は 3 切れ:

1. **残りの持ち主を SHIFT で通す**（小さい）: r3 の [pull-answered-once] の `mq_ask_state[aorg]` は 12-06 13:00 の回が限界として閉じた（害が見えない）。残りは pfs_repl の自己試験が番号で保存・確かめる所（`last_ann_seq[1]`・`[2]`、`last_want_seq[43]`）と r3 の試験用 `mhi_seen[DNODE_MAX]`（2 で [DNODE_MAX] のまま残ると R1 が赤）。合否: SHIFT=5 で pfs・r3 の自己試験が素と同じ PASS、`mhi_seen` を行に。**下調べ（12-06 20:00、/build/rpl/probe.txt）: SHIFT=5 で kdds-ann・pfwide・mtwide・mqwide・mhwide・row-clear 4 つとも素と同じ PASS、違うのは `nodes rows` の node-row だけ（写像の約束、2 で書き直す）＝1 は `mhi_seen` だけが残り、2 に含めてよい**
2. **狭い番号も輪から行を取る**（本体）: ROW_NARROW をやめ、全番号が row_lookup と割り当て（§3 の渡し方）を通る。DNODE_ROWS＝PK_NODE_ROWS（96）、row_id・row_touch も 96。引きはまず線形のまま（答えを変える切れと速さの切れを分ける）。`nodes rows` の「行 0 が番号 0」は新しい約束（狭い番号も行を取る・SWIM の枠を持つ番号は渡さない）に書き直す。合否: R1 5/5 緑・R4・SHIFT の腕の試験（rowshift・rowpush・rowclear）が素のビルドで同じ結果・crown 全バイト同じ（ベアはマクロのまま）・build_all。危ない所: ループで取る方の `pk_node_row` を死んだ番号に呼ぶと 64 行を埋める（region の 7 か所は ALIVE の後で呼ぶと読んだ、ほかは切れの中で全部読む）、行を握ったまま 300 s 待つタスク
- **2 の実装（12-06 20:00 の回、枝 feat/n3-row-narrow、監査待ち）**: pk_node_row.h に PK_NODE_ROWS（96）・PK_ROW_BASE（0）・PK_RING_ROWS、DNODE_ROWS＝BASE＋RING。drpc.c は狭い番号も row_lookup と割り当てを通る（陰性 -DN3R_NARROW_FIXED＝前の形）。試験用 SHIFT=k は輪の最初の k 行を使わない形に（CI の SHIFT の腕と陰性の歯を保つ）。直した試験: `nodes rows`（狭い番号が輪の次の行を取る・見たことの無い番号は行なし）、rowgive は BASE で数える、pfwide は 43 の行で、rowpush は新しい輪で Y の行≠Y・W があるように行を取る。r3 の mhi_seen[DNODE_MAX] は MH_HIST_IGNORE のときだけ。CI の unbounded-N に [n3-rowring]（row_coupling ALL PASS、NC1・NARROW_FIXED で R1 赤）
- 結果（容器 /build/rpl/go4〜go7.txt）: **R1 PASS（5 物とも 64/256/1024 で同じ）・R2 PASS、陰性 2 つで R1 赤**。自己試験 rows・rowgive・rowpush・rowclr・region（narrow 6・super 8・teacher 6）・protect・kdds-ann・pfwide・mt/mq/mhwide・cap・ipw とも PASS（輪と前の形の両方）。生きた rowshift 素 6/6・SHIFT=5 2/2・SHIFT=62 2/2、陰性 REGION_IDX（M 赤）・SELIDX（P1〜P3 赤）・PUSHIDX（rowpush 赤）＝CI の腕は輪でも同じ判定（6b5ba363、go7）。samples/27 PASS、n2c-wide・swim cap（12 台）・n2-mix（旧版 64b7c909 と混ぜる）ALL PASS、build_all ALL OK（6b5ba363）。壊し loopidx は輪の素のビルドで赤 2/2（SHIFT なしで歯がある）。crown aarch64 edf54505・x86 902d7460 同じ（f45f2ae5・6b5ba363）
- 限界: 自己試験が試験用の番号（swim の X・Y・11 など）に取った行を返さない所がある（輪では 300 s 古くなれば渡される）。引きは線形 96（狭い番号も PK_NOSW の中で探す＝protect のループは 64×96 の比べ、未測定）。見たことの無い狭い番号の find は −1（前は番号そのもの）＝呼び手は「持っていない」と読む形で全部書かれていると読んだ（region 3・r3 3・protect 2）

3. **引きを nodemap.h のハッシュへ**（速さだけ）: 答えは 2 と同じ。自己試験で線形とハッシュの答えを乱数の番号列で突き合わせる。測る所: protect の狭いループ（64 番号×行の引き）と region_recompute の 1 回の時間を、線形とハッシュの同時の腕で
   - **下見（12-06 23:45 の回、12-07 00:24）→ 作らない（🧭）**: row_lookup と同じ形の線形の引き（96 行、-O2、この機体、写しの台本 pk-scratch/arkcard/rowbench.c）は見つからないとき 46 ns・見つかるとき平均 30 ns、protect の 64 番号のループ 1 回 3.3 µs（2 回取って同じ）。行は輪で 96 に固定＝DNODE_MAX（64〜1024）に依らない。mind の 1 拍（MT_POLL_MS 500 ms）に対し 1 万分の 1 より小さい。ベアは行の引きを通らない（マクロ）。ハッシュは答えを変えず複雑さだけ増える＝得が見えない。測りの限界: 写しの測り（pk_nosw_enter と row_now の時計の分は入れていない、時計は 1 回 18 ns）。プロファイルで行の引きが 1 拍の 1% を超えたら開き直す
   - **監査-260（12-07）: 「作らない」で PASS。** rowbench.c は row_lookup と同じ形。ただし protect_push_narrow のループは 64 ではなく DNODE_MAX 回（1024 なら 1 物で約 50 µs＋時計）。それでも引くのは物ごとの再告知の時だけ（PROTECT_REANNOUNCE_MS、物の間は間隔を空ける）＝得が見えない結論は変わらない

## 17. 監査-259（12-06 22:00 の回）: RPL・RNR 限界つき PASS → master 60f62847

- 合わせた木＝RNR の先端 86dd35e0（master e08be40f＋RPL＋RNR、容器 /build/au259/a.txt・lv.txt・mx.txt・lv2.txt・lv3.txt）: build_all ALL OK 114、row_coupling ALL PASS（NC1・NC2・NARROW_FIXED 赤）、rowpush 素 2/2・SHIFT=5・62 PASS と PUSHIDX 赤、rowshift 素 2/2・SHIFT=5 2/2・62 PASS と IDX・SELIDX 赤、n2c-wide・swim cap・n2-mix・samples/27 PASS、crown 同じ。監査者の壊し loopidx（素・SHIFT=5）・findfixed（find だけ番号＝行）・ofrow（of_row だけ番号＝行）は赤
- 限界（害は見えていない＝新しい枝にしない）: ① 狭い番号も輪が満ちれば行を断られる（既定は 96＝64＋32 でちょうど、`nodes rowpush` は試験の番号 4 つに行を取る）。輪 6 行・12 台（-DPK_NODE_ROWS=6）でも rowshift・swim cap は ALL PASS＝断られたことを見る試験が無い ② 受け取りの道は線の上の送り手の番号で行を取る（狭い番号の偽りでも輪を埋められる、前は広い番号だけ）③ SHIFT のビルドでは rowpush の W の検査が無い（note）、loopidx は持ち主への push で赤 ④ §15 の「loopidx は素では緑」は輪では古い（素でも赤）

## 18. 限界①を試験に＋害の直し（12-07 04:25 の回、枝 test/n3-rowfull → fix/region-rowless、監査-261 限界つき PASS）

- 試験 `tests/unbounded/run_n3_rowfull.sh`（中継＋6 台、id 0 は他の準備の 20 s 後に起動）。`nodes` の新しい行 `[rows] used U/C refused F given G`（swim_nodes_print、hosted だけ）を見る: F1 行がある・F2 C≥N なら U=N・F=0、C<N なら U=C・F>0・F3 region は行のある番号だけ・F4 生きている・F5 coordinator が 1 つ
- **害（輪 4・6 台）: 行の無い生きた仲間は region に入らず、coordinator も割れた**（id 0 を後に起動: 直す前 2/2 赤、6 台で 2 つ・3 つに割れる。同時起動では 4 回中 2 回）。直し＝region_recompute で行の無い仲間も coordinator（最小の番号）の候補にする。size と表は行のまま（protect の cap_target_r が行で届く数を使う）。直した木 2/2 ALL PASS、陰性 NC_REGION_ROWLESS で F5 だけ赤、NC_NO_REFUSE_COUNT で F2 だけ赤、輪 96 ALL PASS、rowshift 素・SHIFT=5 2/2、crown 同じ
- 限界: ① 輪が満ちると region の size は台ごとに違う（4 of 6）、supernode も行で選ぶ（行の無い仲間は選ばれない→§19 で直した）② refused は呼びの回数（行の無い番号は毎 tick 数える＝数千）③ SHIFT のビルドでは used に飛ばした k 行も入る（KS5 で used 11）④ 既定の輪 96 で満ちるのは 96 番号を超えたとき（300 s で渡る）、実際の群れでは未測定
- 監査-261（12-07 06:00、efcb977b、容器 /build/au261/a.txt）: 輪 96 2/2・輪 4 2/2 ALL PASS、NO_REFUSE_COUNT→F2 だけ赤、REGION_ROWLESS→F5 だけ赤。監査者の壊し: 狭いループの coordinator を外す→F5 赤、行の無い仲間を size に数える→F3 赤、**広いループの coordinator を外す→緑（広い番号の腕が無い＝限界）**、id 0 を同時に起動する版では ROWLESS が 2 回中 1 回緑（遅らせる起動が試験の歯）。crown 同じ。限界: coordinator が自分の表に無い番号になりうる（dkva は番号で送る、害は未測定）

## 19. 輪が満ちても supernode・先生を 1 つに（12-07 22:15 の回、枝 test/n3-rowfull-sn → fix/region-supercap、監査-263 限界つき PASS）

- 害（F6、N3RF_SUPER=1＝全台が supernode 志願、輪 4・6 台）: rows_select は行のある番号しか見ないので、台ごとに「自分が行を持っている一番小さい番号」を選び、supernode が割れた（直す前 2/2 赤＝1:4:1・1:5）
- 直し（hosted だけ）: 能力の bit0・bit1 を行に加えて SWIM の枠にも持つ（SWIM_PEER.cap01、region_set_*_capable が書く、枠を渡すと 0 に）。region_recompute の狭いループで、行の無い ALIVE・tau 内の番号のうち能力のある一番小さい番号を覚え、region_supernode・region_teacher は行の選びとの小さい方を返す。陰性 -DN3R_NC_SUPER_ROWLESS
- 実測（容器 /build/rowfull/sc.txt）: 直し 2/2 ALL PASS（6 台とも node0）、陰性で F6 だけ赤、輪 4 SUPER なし・輪 96 SUPER ALL PASS。CI の [n3-rowfull] に輪 4 SUPER と陰性を足した
- 広い番号の腕（監査-261 の限界）: N3RF_WIDE=1＝全台が広い番号 300+i（試験の口 PKERNEL_N2C_TEST_WIDE0）。輪 4 で直した木 3/3 ALL PASS、広いループの行の無い coordinator の行を消す壊しで F5 赤 2/2、陰性 REGION_ROWLESS で F5 だけ赤 2/2、輪 96 広い ALL PASS（容器 wt2.txt・wn.txt、build_all と並走）。**tau は広いとき 1000 ms**: 250 ms では直した木でも 2/5 赤＝広い仲間の RTT（v2 PING）が 25〜267 ms で、250 を超えた 1 台が id 300 を region から外した（行ではなく tau の割れ、wf1.txt）。CI に広い腕と陰性を足した
- 限界: ① 枠（SWIM_PEERS）も満ちれば能力が読めず同じ割れ方（N4 の階層の仕事）② 先生（bit1）は生きた試験で動かしていない（同じ道を通るだけ）③ 選ばれた行の無い supernode は region の member 表に無い＝表で引く他の仕事との食い違いは未測定 ④ 広い仲間の RTT が狭いより大きい理由は調べていない（台帳に積む）
- 監査-263（12-08 01:00、master a0bdee6c と合わせた木、容器 /build/au263 の a.txt・b.txt）: ci.yml の段そのまま rc 0（8 腕とも期待どおり）、crown 同じ。壊し: 広いループの行の無い coordinator を消す→F5 赤 2/2、swim_cap_note を書かない→F6 赤 2/2。**rl_pick の比べを逆にする壊しは 1 回は 6 台とも node1 で揃い F6 が緑**＝監査で F7（supernode＝coordinator＝最小の番号、N 台とも）を足した: 直し 3/3（輪 4 2・輪 96 1）PASS、逆の比べ 2/2・陰性 SUPER_ROWLESS で F7 赤。限界: 枠を渡しても cap01 を残す壊しは緑 2/2（試験の 6 台では枠が渡らない）、行の無い番号を他へ伝える cap_byte は行から読むので能力 0 を伝える（本人の言葉で直る、害は未測定）

## 20. CAP-RELAY（12-08 02:55 の回、枝 fix/cap-relay、監査-264 で限界つき PASS）

§19 の限界「cap_byte は行から読むので、行の無い番号のうわさを能力 0 で伝える」の直し。cap_byte（中継の全部の場所が使う 1 関数）は、行の無い番号なら枠の cap01（swim_cap_of）の bit 0・1 を送る。試験 `nodes caprelay`（in-proc、狭い番号 61 に行を取らずに枠だけ持たせ、cap01 を 0〜3 にして cap_byte を読み戻す。枠は戻す）: master で bit 0・1 が赤 2/2 → 直しで PASS。陰性 -DSWIM_NC_CAPRELAY_ROWONLY。CI は [n2-mix] の段。限界: 生きた群れで「本人と直に話さない台がうわさだけで能力 0 を取る」形は作っていない（害は未測定のまま、直しは伝える値だけ）。広い番号は枠が無いので前のまま 0
- 監査-264（12-08 03:55、UND・MHS と合わせた木 audit/a264、容器 /build/au264）: `nodes caprelay` PASS、crown aarch64 edf54505・x86 902d7460 同じ。私の壊し（枠の bit 0 だけ送る、`& 1u`）→ teacher と両方の行が赤 2/2。限界は上のまま（生きた群れの害は未測定）。UND・MHS は同じ書き換えの 2 回目で FAIL（1-4・1-7 の行）、CRL だけ合流
