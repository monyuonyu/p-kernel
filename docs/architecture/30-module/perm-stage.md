# 2-1 権限の段階 — 最初の切れ（設計メモ）
<!-- vmodel rung: PARTIAL -->
<!-- vmodel certs: [perm-stage] -->

ROADMAP 2-1（外部レビュー §4）。8 つの段階 L0 見る・L1 覚える・L2 学ぶ・L3 発信する・L4 自分のモデルを変える・L5 コードを書く・L6 コードを配る・L7 OS を変える、について「今どこまで許されているか」を 1 か所で読み、変わったら経歴に残す。全体の決まり 5（AI は自分の権限の範囲を変えない）に従い、**この切れは関門を読むだけで、何も拒まず、関門も足さない**。

## 形

- **道の表**（`arch/common/perm.c` の `perm_paths`）: 段階ごとに「どこで（file・行・その行の記号）・誰が起こせるか（self／net＝仲間／web／console＝持ち主）・どの関門に従うか」
- **関門**（いまコードが見ているものだけ）: stop・網（上がったか、`leave` していないか）・web の窓・反射の盾（拒否を数えない読み口 `reflex_shield_active` を足した）・libtcc・`PKERNEL_SPROUT=1`・`SELFC_ISOLATE=0`・hosted では動かないもの
- **段階の判定**: 関門が 1 つも閉じていない道を「開いている」とする。console 以外の開いた道が 1 本でもあれば、その段階は allow（持ち主の console は数えない）。stage は L0..Lk が全部 allow の最大の k
- **経歴**: 許された組（8 ビット）が前の記録と違えば、自己の系譜 `self/lin` に種類 8（`LM_SELF_EV_PERM`、uv＝組＋理由）を 1 件積む。起動時・関門を動かす console のコマンド（stop・leave・join・net・reflex）の後・`perm` を見たとき。`perm history` が系譜を検証しながら読む（`self_walk` は 12 件までなので、同じ検査で長く辿る読み手を足した）
- hosted だけ（crown は変わらない）

## コードを読んで分かったこと（表に正直に出す）

| 段階 | 関門の無い道（いま） |
|---|---|
| L3 | p-fs に保存したものは全部、地域へ複製される（`pfs_repl.c`、stop を見ない） |
| L4 | 仲間から来た重みの合体（`mw_fold_region`）に署名の検査が無い |
| L6 | `genome sprout` は地域から来たコードを署名なしで動かす。`SELFC_ISOLATE=0` は受け入れの検査を飛ばす |

L5 は hosted に自分でコードを書く道が無い（`selfc save` は決まった見本）。L7 も無い（kloader はベアだけ、OTA は試験のビルドだけ）。

（L1 の網の授業の橋と、console の student の学習・合体・region が stop を見なかった穴は塞いだ＝[stop-cradle]・[stop-student]）

Web の chat（galaxy の `{"t":"chat"}` → `student_chat_generate`）が検算済みの勝者を DLB の輪に積む道は L1（輪に積むだけ、学ぶのは DMN＝L2 の dmn.c の行）。関門は stop（止まりの間は held、[stop-chat-enq]）と web。web /teach と同じ関門なので、表に足しても `perm` の段階は変わらない（12-11 PERM-CHAT-ROW）。console の `student dlb ask`・`student dlb`（student_shell.c 2172・2193・2230）も同じ口（student_chat_generate）から同じ 1706 の関門で積む＝L1・console・stop の行も足した。記号は 1706 にしか無い `an > 0 && st_stop_holds_learning()`（定義の行に逃げない、監査-275）

## 試験 [perm-stage]（`tests/host/run_perm_stage.sh`、master で赤＝`perm` が無い）

p1 8 段階が順に／p2 stage が段階の行と合う／p3 `stop now` で L1 が deny になり、同時に `mind teach` が拒まれる（表と関門の振る舞いが一致）、`stop resume` で戻る／p4 経歴が boot・stop・stop の 3 件／p5 再起動しても同じ 3 件（同じ組なら積まない）。陰性: `-DPERM_NC_NO_HIST` で p4・p5、`-DPERM_NC_LIE`（stop を開いていると読む）で p3 が赤（変化が記録されないので p4・p5 も）。

## 限界

- 表は手で書いた。行ごとに file・行・その行にある記号を持ち、`tools/permcheck/permcheck.py`（2-8m の最初の一歩、CI）が記号がファイルから消えれば赤、行がずれただけなら警告と `fix` での書き直し（無関係な編集で赤にしない）。同じ記号が別の所にもあると関門を消しても警告どまりだった（監査-275、29 行中 23 行）ので、`fix` が記号の出現回数を `tools/permcheck/symcounts.txt` に書き、回数が**減ったら赤**（LESS）、増えた・控えが無いのは警告（12-11 PERMCHECK-NEAR）。関門が正しいか・道が全部かは見ない（2-8m の本体）。p3 が振る舞いと突き合わせているのは stop と L1 だけ
- 網からの署名つきの停止・脅威で上がった盾は、次の記録の機会まで経歴に入らない（その間に行って戻った変化は残らない）
- 経歴は永続の p-fs（PKERNEL_PFS_DIR か ARK）のときだけ書く。メモリだけの台では 1 件も残らない（12-11 PERM-MEMONLY: 起動ごとの 4 ブロックと仲間の複製が 64 の表を埋めた）
- 拒むのは 2-2・2-8 の仕事
- 監査-276（12-12）で測った permcheck の逃げ道（どれも記号を文字として見るため）: ① 関門を殺して記号を同じ行の注釈に残す ② 関門を消して同じ記号の使い所を別に足す（回数が同じ）③ `symcounts.txt` ごと消す（全行が NOCOUNT の警告で PASS、消したことは diff に出る）。①②は 2-8m の本体（呼び出しの図）、③は作業キュー PERMCHECK-COUNTS＝控えのファイルが無い、または行の半分以上に控えが無いと赤（NOCOUNTS）にした（12-12、新しい 1 行だけなら警告のまま）。監査-277: 控えの 1 行だけ消してその関門を殺すと PASS（③'、diff には出る）。①の方が楽に抜けるので守りは下がらない＝限界として残す
