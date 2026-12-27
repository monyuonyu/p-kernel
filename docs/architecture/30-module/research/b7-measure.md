# B7 の最初の測り: 今の S・M を束に当てる（#54・#66 の 2）

設計は conversation-continues.md（§3 の 5、線は §4）。ここは測り方と結果の記録だけ。

## 測り方（測る前に固定、12-27 11:0x）
- 道具: tests/llm/b7_measure.py（b7_student の生徒を b7_conv の M1〜M3 に）。束 b7_conv3.jsonl 120 本、student.c は master と同じ（git diff で 0）
- 腕 4 つ。どれも製品の生まれの種 STUDENT_SEED 0x0BABE:
  - S0・M0: 新品（学ばない）
  - S8・M8: 製品の既定の作り方そのまま＝新品から `baby 8 0.001 32`（TEACHER_FIXTURE、英語 4155 B）で学び、製品が書いた ns1_student.bin を読む（pk-scratch/a330/make_sm.sh、木は master f8d8dc0d、段は PKERNEL_DEVICE_TIER）
- 数: M1・差し替えた文脈の M1・M2、M3 は生成の種 1 と 2 の両方（中央値・3 往復の割合・落ちた理由）
- 見込み: 0 往復（英語だけで学んだ脳。日本語のバイト列は見たことが無い）
- 比べる相手: 何も学ばない規則の最良 44.2%（b7_rules.py）。新品の S・M
- 「種 2 つ」（C1）: 製品の学びは種 1 つ（0x0BABE）。**種 1 つで C1 を落ちれば C1 は落ち**（両方の種が要るため）。種 1 つで C1 を越えたときだけ、2 つ目の生まれの種（B6L_TEST_HOOK の PKERNEL_B6L_SEED）で作り直して測る
- 学んだと言うのは C1 を越え、かつ 3 往復の割合が両方の生成の種で 44.2＋9＝53.2% 以上のときだけ
- 2 回走らせて同じ数かを見る。測った後に線も束も動かさない

## 結果
（測った後に書く）
