# 心を説明するコマンド（ROADMAP 1-4、設計メモ）
<!-- vmodel rung: CLOSED -->
<!-- vmodel certs: [mind-explain] [mind-prov] `run_mind_explain.sh` `run_mind_provenance.sh` `ump-x86_64` -->

2026-10-04。外部レビュー §67「AI の記憶を人間が監査できるインターフェース」。最初の1つ `mind explain <鍵>` を作る。

## 何を出すか
- current: 今の答え（engram の値）。持っていなければ「none held」（教わっていない、または追い出した。重みは答えうるので `mind ask` を案内する）
- learned: 誰から（別のノードなら番号と名前、ここで教えたなら「taught here」）、prov が残っているか、ローカルの seq
- consolidated: PENDING／RETAINED と睡眠の回数、salience
- revision: 1-3a の履歴（`mc_hist`）のうち、この鍵の行。あわせて残っている数と落ちた数（「revised:」は `mind teach` の書き換えの行がすでに使っているので避けた）

## 決めたこと
- **読むだけ。** `mind ask` は投票（乱数を進める）・salience の加算（LM-13）・want の加算（LM-14）・DMN の起動・galaxy と内受容のイベントを起こす。監査のための読みが「何を忘れるか」を変えてはいけないので、explain はどれもしない。`m_quiesce` で睡眠の回の途中を読まないことだけはする
- **hosted だけ**（1-3a と同じ。`mind` はベアメタルのシェルに無く、crown は動かない）
- レビューの例の「current generation」は今は出さない。世代の定義（ROADMAP 1-5 の「今の版」）がまだ無いため

## `mind provenance`（2026-10-06）
- 持っている事実を全部、鍵ごとに1行: 今の値、教えた者（explain の learned: と同じ文。共通の `m_teacher_puts`）、ローカルの seq、PENDING／RETAINED。最後に教えた者の種類ごとの数
- 読むだけ（explain と同じ決まり）。`mind history`（学び・引き寄せ・改訂・忘却の時系列）は、出来事の記録そのものがまだ無いので作っていない（改訂だけなら `mind conflicts`）→ 下の §history（12-08）で作った

## `mind history`（2026-12-08 02:55 の回、枝 feat/1-4-history）
- 記録が揃った（mind.fq＝今の事実、mind.mc＝書き換え、mind.mf＝忘れ。1-7）ので作る。この心が一度でも持った値を、届いたときのローカルの seq の順に 1 行ずつ、行方つき: held now／superseded by "<値>" <教え手>／forgotten
- 順の鍵は seq（時刻 at_ms は命ごとに 0 から＝命をまたいで比べられない。r3_fq_seq は mind.fq で続く）。書き換えの記録は失った値の seq（lost_seq）、忘れは忘れた事実の seq
- ここに seq の無い記録（届いて拒んだ値・仲間から履歴として聞いた記録）は並べず数だけ言う（中身は `mind conflicts`）
- 試験 tests/host/run_mind_history.sh（1 台・2 つの命）: h0 忘れが起きた（VOID の見張り）、h1 命 1 で sea（seq 1、忘れ）→ sky blue（seq 2、green に置き換え）→ sky green（seq 3、今）→ night black（今）の順、h2 kill -9 の後も同じ順、h3 2 回続けて出すと同じバイト（読むだけの証明ではない＝salience は出さない。限界）。master で h1〜h3 赤。陰性 -DMIND_HISTORY_NOSORT（並べない）で h1・h2 赤
- 同じ書き換えの 2 回目（blue→green→blue→green）は、前は 1 つの記録に畳まれて seq 3 の行が無かった（監査-264）。lost_seq が違えば別の記録にした（survival-4.md §6）。undo が戻した値の行には「, by mind undo」を付ける（試験 run_mind_repeat.sh r4）
- 限界: 引き寄せ（pull）や重みの更新は出来事として残していないので出ない。網で来た値は「from node N」の教え手で分かるだけ
- 限界（監査-266）: 書き換えの記録は全部の鍵で 8 つの輪（MC_MAX）。1 つの鍵を 8 回書き換えると他の鍵の記録が押し出され、その値の行は history から黙って消える（足の行は落ちた数を言わない。explain は「older dropped」を言う）。→ 12-09 足の行に落ちた数を出した（fix/mhs-ring、`history: D superseded and F forgotten record(s) dropped from the rings`、試験 run_mind_history_ring.sh g0〜g2・陰性 -DMIND_HISTORY_NODROP）。仲間から聞いた記録を後でここでも見たとき、lost_seq は仲間の seq のまま（並びがずれうる、試験なし）
- 試験 `tests/host/run_mind_provenance.sh`（5項目）。陰性コントロール `-DMIND_PROVENANCE_TOUCHES` で prov-readonly が赤。「別のノードから」の行は1台では出ない（試していない）

## どう測るか
- `tests/host/run_mind_explain.sh`（1台、網なし、CI の UMP x86_64）。8項目。読むだけの確かめは「explain を3回したあとの ask が salience=2」
- 陰性コントロール: `-DMIND_EXPLAIN_TOUCHES`（explain が salience を加算する）で explain-readonly が赤
