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
| L2 | console の `student sleep`（stop を見ない） |
| L3 | p-fs に保存したものは全部、地域へ複製される（`pfs_repl.c`、stop を見ない） |
| L4 | 仲間から来た重みの合体（`mw_fold_region`）に署名の検査が無い。`student merge` は stop を見ない |
| L6 | `genome sprout` は地域から来たコードを署名なしで動かす。`SELFC_ISOLATE=0` は受け入れの検査を飛ばす |

L5 は hosted に「自分でコードを書く」道が無い（`selfc save` は console からの決まった見本）。L7 は hosted では動く道が無い（kloader はベアだけ、OTA は試験のビルドだけ）。

（L1 の網の授業の橋が stop を見なかった穴は fix/stop-cradle で塞いだ＝[stop-cradle]）

## 試験 [perm-stage]（`tests/host/run_perm_stage.sh`、master で赤＝`perm` が無い）

p1 8 段階が順に／p2 stage が段階の行と合う／p3 `stop now` で L1 が deny になり、同時に `mind teach` が拒まれる（表と関門の振る舞いが一致）、`stop resume` で戻る／p4 経歴が boot・stop・stop の 3 件／p5 再起動しても同じ 3 件（同じ組なら積まない）。陰性: `-DPERM_NC_NO_HIST` で p4・p5、`-DPERM_NC_LIE`（stop を開いていると読む）で p3 が赤（変化が記録されないので p4・p5 も）。

## 限界

- 表は手で書いた。行ごとに file・行・その行にある記号を持ち、`tools/permcheck/permcheck.py`（2-8m の最初の一歩、CI）が記号がファイルから消えれば赤、行がずれただけなら警告と `fix` での書き直し（ほぼ毎回編集される usermain.c・r3 で無関係な変更を赤にしない。同じ記号が別の所にもあると消えても警告どまり）。関門が正しいか・道が全部かは見ない（2-8m の本体）。p3 が振る舞いと突き合わせているのは stop と L1 だけ
- 網からの署名つきの停止・脅威で上がった盾は、次の記録の機会まで経歴に入らない（その間に行って戻った変化は残らない）
- 拒むのは 2-2・2-8 の仕事
