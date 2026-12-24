# 記録と答えが台によって食い違う（#62 の 5・6）

2026-12-24。枝 fix/mw-epoch0。

## 再現（master 12d92680、1 台の機械の中の hosted 5 台、中継 1 つ）

`pk-scratch/msane/rep5.sh`: 台 1 が `mind teach sky green`、5 台とも `mind wait 90` のあと `mind ask sky`。

- 1 回目: **教えた台 1 だけが "smooth"**、台 2〜5 は "green"。台 1 の記録は `fact seq=1 state=RETAINED yhat=1`（＝green）のまま、`[teach-consolidated] FAIL`。台 1 は sleep で覚えた後（merge_epoch 10）、**まだ一度も sleep していない 3 台の重み（epoch 0）を Path W で平均に混ぜていた**（自分は 1/4 の重さ）。RETAINED の事実は 10/10 回の後もう sleep で教え直さないので、覚えた仲間を混ぜるまで答えが外れたまま
- 2 回目: 台 1 は仲間 1 台だけを混ぜ、5 台とも green
- 報告の形（teacher_agree 0）は出なかった: 1 台で 16 の鍵に "full" を教え、読めた 11 個はどれも teacher_agree 100（5 個は機体が混んで時間切れ）

= 「記録は全台で正しいのに答えが違う」は、**合体の薄まり**で起きる（読み違いでなくても）。出るかどうかは合体の時機しだい。

## 直し: epoch 0 の仲間を合体に入れない

`mw_fold_region` で epoch 0 の仲間を飛ばす（印を付けないので、epoch 1 以上になれば混ぜる）。再起動した台は epoch を復元する（r3_incontext.c の読み戻し）ので締め出さない。

試験 `tests/host/run_mw_epoch0.sh`: 台 1 が覚えた後、**sleep しない 4 台**（試験用の印 -DMW_TEST_SLEEPLESS と環境変数。epoch 0 のままの仲間を決まって作る）が加わり、台 1 が `mind merge` を 6 回。陰性 -DMW_NC_FOLD_EPOCH0（前の合体）: 3 台を混ぜて **"smooth"（記録は green）＝E2・E3 が赤**。素: 4 台とも飛ばして green、ALL PASS。既存の [mw-guard]・42_one_mind・run_r3_epoch_restart は枝で PASS。

## 限界

- 学びかけ（epoch 1〜9）の仲間も薄める。最初の試験（sleep を止めない形）では、台 1 は epoch 0・1・1 の 3 台を混ぜても green だった＝場面が作れず、陰性も緑（墓の表）
- 違うことを学んだ台どうしの薄まり（LM-10 の「単純な平均は失う」）はそのまま

## 墓の表

| 仮説 | 条件と比較対象 | 結果 | 原因 | 次に試す仮説 |
|---|---|---|---|---|
| 遅れて加わる 4 台で、epoch 0 の台を混ぜる場面が作れる | run_mw_epoch0.sh の最初の形、陰性を先に 1 回 | 陰性で E2 緑・E1 赤（epoch 0 の台は 1 つだけ） | 加わった台が mind/have で sky を引き、すぐ sleep を始めた | 加わる台の sleep を試験の印で止める（→ 緑。上の試験） |

## おすすめ（次）

1. 本当の直しは「合体の後の見直し」: 合体したら RETAINED の事実を `mind ask` と同じ読みで確かめ、記録と違うものは PENDING に戻す（自分の記録で教え直す）。教え直しは epoch を進めるので、仲間がまた混ぜる→また見直す、の往復が止まるかを先に測る
2. 報告の teacher_agree 0 の形は、原文の教えの列が無いと再現できない

## 6: 覚えておける件数（R3_FQ_MAX = 4）

今は上げない。上の食い違いが直り切らないうちに件数を増やすと、外れた答えが増えるだけ。B7（会話が続く）は事実の待ち行列ではなく文脈の器を使う設計なので、B7 の第 1 切れの後に「何件で何が困るか」を測ってから決める。
