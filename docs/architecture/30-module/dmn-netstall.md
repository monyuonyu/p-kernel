# DMN-NETSTALL: 赤子の蒸留が hosted の net_task を止める（直しの設計）
<!-- vmodel rung: PARTIAL -->
<!-- vmodel certs: `run_dmn_netstall.sh` -->

2026-12-11 22:00 の回。台帳の行 DMN-NETSTALL の直しの設計。試験先は `tests/host/run_dmn_netstall.sh`（[dmn-netstall]）。

## 1. 何が起きているか（読みと測定）

- hosted は SIGALRM で本当に横取りする（`arch/linux/x86_64/preempt.c` maybe_preempt）。例外は 3 つ: PK_NOSW の区間の中・pool の仕事中・libc の中。
- `ST_TRAIN_STEP`（student.h）は 1 パス（zero_grad・forward・backward・adam）を**まるごと 1 つの PK_NOSW の区間**で包む。st_forward・st_backward も関数ごとの区間。22 MB の赤子では 1 パス約 120〜300 ms、その間 net_task は poll できない。
- だから K（ST_DMN_PASS_BUDGET）を減らしても gap の**数**が減るだけで**大きさ**は変わらない（12-11 19:05 の回の PASS_BUDGET=1: 1 つ 190〜240 ms）。
- 試験先（容器 /build/dns、98e67911＋試験）: そのままの木で 100 ms 超えの gap 49 回・パス 40 回＝ほぼ 1 パスに 1 回。

## 2. 直し（おすすめ）: パスの中で「息継ぎ」し、割り込まれたらそのパスを捨てる

1. **息継ぎ**: `pk_nosw_breathe()`（hosted の preempt.c だけ）＝今の task の NOSW の深さを一度 0 にして溜まった切り替えを行い、深さを戻す。st_forward・st_backward の**層の境目**で、`m->breathe` が立っているときだけ呼ぶ。立てるのは DMN のパス（sleep_rounds_resume）だけ。
2. **割り込みの検出**: 2 つの数を持つ。`st_cache_epoch`（cache_get のたびに +1。**cache_get は置き場を free して確保し直す**＝息継ぎの間に別の forward が走ると、こちらの c は解放済み）と `st_breathe_gen`（student_consol_abort で +1＝書き手が来た）。**息継ぎの直後に**どちらかが動いていたら、その場で forward/backward から抜ける（解放済みの置き場に触らない）。DMN はそのパスを捨てる（grad を 0 に、adam をしない、カーソルを進めない＝同じ番号をやり直す）。捨てた数は `cradle probe-canon` の後ろの 1 行に出す。
3. adam は息継ぎしない（今どおり 1 つの区間）。

**決定性**: 割り込みが無ければ演算の順も値も同じ＝バイト同一（cooperative-yield-plan §2.2 の約束と同じ形）。読むだけの割り込み（chat の kv_step）は w を変えないので、やり直したパスは同じ値になる。書く割り込みは今どおり abort するので、バッチは新しく始まる。

他の案と、選ばなかった理由:
- K を 1 に・毎拍呼ぶ: gap の大きさが変わらない（§1）。
- 影のモデルで学んで最後に入れ替える: メモリが倍（22 MB＋Adam の 2 倍）、電話の台で無理。
- 区間を外すだけ: 他の task の forward が置き場を上書きし、壊れた grad で adam が走る（検出が要る）。

## 3. 試験

- [dmn-netstall] g1（IDLE の後の 100 ms 超え ≤ 1）・g2（最長 ≤ tau 250）・g3（パス ≥ 4）。試験先の木で g1・g2 赤、`-DST_DMN_INTERVAL=1` で g3 赤（空の緑を捕まえる）。
- 直しの陰性: `-DDNS_NC_NO_BREATHE`（息継ぎしない）で g1 赤。
- 割り込みの腕 `NS_POKE=1`（p1）: 蒸留の間に `cradle probe` を 4 秒ごと。捨てたパスの数（dropped=）を出し、最後まで生きていることを見る。**捨てない陰性（解放済みの置き場に書く）は作っていない**＝検出の歯は試験で示していない（限界）。
- 既存: [yield] のバイト同一・[st-replay]・stop-student・cradle の試験が緑のまま。

## 4. 変えないもの・限界

- ベアは student.c を作らない＝息継ぎの関数は hosted の preempt.c だけ。crown は測って同じことを示す。
- aarch64 hosted（arch/linux/aarch64/preempt.c）にも同じ関数を足す。
- 1 層の中の最長の区間（約 30〜60 ms の見込み）は残る。遅い機体で足りるかは測る。

## 5. 結果（12-11 22:00 の回、実装者の測定。監査待ち）

容器 /build/dns3（5ebe704f）: 直し 2/2 ALL PASS（100 ms 超え 1・0 回、最長 131 ms、40 パス）、陰性 NO_BREATHE は g1 赤（40 回、最長 265）、p1 は 27 パス・捨てた 1・最後まで生存。40 パスの canon_probe は直し 2 回・陰性・直す前の木とも 2.9536（4 桁の一致まで）。[yield] rc=0（ただしネイティブのビルドで息継ぎの道を通らない）。aarch64 ホスト版のビルド OK・警告 57。別の発見: `cradle probe` 自体が 1.4〜1.9 秒 net_task を止める（評価がまるごと 1 区間）。
