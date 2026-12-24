# コードレビュー台帳（どこを、どこまで読んだか）

リポジトリの**全部のコード**のうち、どのファイルをいつ読んだかの記録。未解決の穴の一覧
（[gap-ledger.md](gap-ledger.md)）とは別のもの。ここは「見た場所の地図」だけを持つ。

- 1ファイル1行の記録: [review-coverage.tsv](review-coverage.tsv)（パス、行数、読んだ時の中身の git blob、日付、深さ、メモ）
- 深さ: `read` = 全行を読んだ、`tool` = 解析ツールに掛けただけ、行が無い = まだ
- 中身の blob を持つので、**読んだ後に変わったファイル**は道具が自分で見つける

```sh
python3 tools/review_coverage.py              # 場所ごとの表（読んだ／その後変わった／まだ）
python3 tools/review_coverage.py --list       # まだ・変わった ファイルの一覧
python3 tools/review_coverage.py --mark 2026-12-23 "メモ" ファイル...   # 読んだら記録する
```

「読んだ」は「バグが無い」ではない。対象外: 文章（.md .txt）、画像、記録（.log）、試験の固定データ。

## 記録

| 日付 | 範囲 | 読み方 |
|---|---|---|
| 2026-12-23 | 全行（下の表） | 34 区画に分け、区画ごとに AI の読み手 1 人が全行を読んだ。受信口は別に 1 回先に読んだ。例外: `tests/host/ark_hkdf_vectors.h` の 16 進データは目で読まず、独立の Python HKDF で照合。`arch/common/web/galaxy.html` の機械翻訳の行は形だけ見た |
| 2026-12-24 | 製品コードの直した所（235 ファイル、約 7,600 行の差分）と、master に新しく入った分 | 直した本人ではない読み手 3 人が差分を読み直した。新しいバグが見つかり（実害のあるもの 8 件）、直した |
| 2026-12-24 | 直した試験の台本と CI | 別の読み手 1 人。2 件見つかり、直した |

## 直さずに閉じたもの（2026-12-24 に決めた）

- **仕様とする**: x86 の利用者プログラムは、時計の変更、再起動、タスク切替の禁止ができる。作れる物の数に上限は無い
- **既知の限界**: 学習の時計（`r3_incontext.c`）は、網の仲間が大量に送り続ければ進められる。止めるには通信の決まりの変更が要る
- **既知の限界**: 前の版のバグで壊れて保存された `mind.rw` は見分けられない（新しく壊れることは無い）
- **対象外**: 使っていない基板用の上流コード（`kernel/mtkernel3`）で見つかった約 25 件

## 2026-12-24 の時点の地図（直した後）

| 場所 | 行数 | 読んだ | その後変わった | まだ |
|---|---:|---:|---:|---:|
| arch/common | 100215 | 100215 | 0 | 0 |
| tests/llm | 37686 | 37686 | 0 | 0 |
| kernel/mtkernel3/kernel | 30827 | 30827 | 0 | 0 |
| tests/host | 30610 | 30497 | 113 | 0 |
| arch/x86 | 16992 | 16992 | 0 | 0 |
| kernel/mtkernel3/include | 9762 | 9762 | 0 | 0 |
| arch/aarch64 | 8872 | 8872 | 0 | 0 |
| arch/linux/x86_64 | 8076 | 8076 | 0 | 0 |
| arch/linux/aarch64 | 7746 | 7746 | 0 | 0 |
| android/app | 6824 | 6824 | 0 | 0 |
| .github/workflows | 6250 | 6250 | 0 | 0 |
| arch/linux | 6207 | 6207 | 0 | 0 |
| boot/x86 | 6169 | 6169 | 0 | 0 |
| samples/11_distributed | 5058 | 5058 | 0 | 0 |
| kernel/mtkernel3/lib | 4871 | 4871 | 0 | 0 |
| lib/libc | 3145 | 3145 | 0 | 0 |
| relay | 2913 | 2913 | 0 | 0 |
| tests/x86 | 2413 | 2413 | 0 | 0 |
| tests/ci | 2019 | 2019 | 0 | 0 |
| tests/web | 1929 | 1929 | 0 | 0 |
| tests/unbounded | 1626 | 1626 | 0 | 0 |
| tests/aarch64 | 1599 | 1599 | 0 | 0 |
| userland/x86 | 1542 | 1542 | 0 | 0 |
| tools/galaxy | 1509 | 1509 | 0 | 0 |
| boot/aarch64 | 1408 | 1408 | 0 | 0 |
| docs | 1257 | 1257 | 0 | 0 |
| samples/02_rtos | 886 | 886 | 0 | 0 |
| tools/sim | 859 | 859 | 0 | 0 |
| boot/linux | 798 | 798 | 0 | 0 |
| arch/windows | 780 | 780 | 0 | 0 |
| samples/25_survival_fs | 777 | 777 | 0 | 0 |
| samples/01_posix | 730 | 730 | 0 | 0 |
| samples/10_ai | 608 | 608 | 0 | 0 |
| samples/07_network | 583 | 583 | 0 | 0 |
| samples/36_relay_measure | 567 | 567 | 0 | 0 |
| kernel/mtkernel3/config | 532 | 532 | 0 | 0 |
| tests/model | 530 | 530 | 0 | 0 |
| kernel/mtkernel3/etc | 502 | 502 | 0 | 0 |
| tools/android | 486 | 486 | 0 | 0 |
| samples/41_shared_mind | 465 | 465 | 0 | 0 |
| samples/13_survival_loop | 464 | 464 | 0 | 0 |
| samples/22_composite | 461 | 461 | 0 | 0 |
| boot/linux_x86_64 | 450 | 450 | 0 | 0 |
| samples/30_ark_crash | 445 | 445 | 0 | 0 |
| tests | 444 | 444 | 0 | 0 |
| include/lib | 432 | 432 | 0 | 0 |
| tests/android | 423 | 423 | 0 | 0 |
| boot/windows | 417 | 417 | 0 | 0 |
| arch/linux/include | 409 | 409 | 0 | 0 |
| android | 408 | 408 | 0 | 0 |
| samples/28_plural_protect | 408 | 408 | 0 | 0 |
| samples/47_pull_teach | 407 | 407 | 0 | 0 |
| samples/06_system | 387 | 387 | 0 | 0 |
| samples/29_latency | 371 | 371 | 0 | 0 |
| samples/08_system | 368 | 368 | 0 | 0 |
| tools/cimetrics | 361 | 361 | 0 | 0 |
| samples/46_belief_revision | 348 | 348 | 0 | 0 |
| tools/n2scan | 347 | 347 | 0 | 0 |
| samples/03_ipc | 345 | 345 | 0 | 0 |
| samples/37_ark_merkle | 338 | 338 | 0 | 0 |
| samples/27_protect | 325 | 325 | 0 | 0 |
| samples/32_collective_learn | 320 | 320 | 0 | 0 |
| samples/35_parallel_infer | 318 | 318 | 0 | 0 |
| samples/42_one_mind | 298 | 298 | 0 | 0 |
| tools/vendordiff | 297 | 297 | 0 | 0 |
| tools/mouthd | 294 | 294 | 0 | 0 |
| tools/permcheck | 280 | 280 | 0 | 0 |
| samples/38_galaxy | 276 | 276 | 0 | 0 |
| samples/39_ark_profile | 273 | 273 | 0 | 0 |
| tests/windows | 273 | 273 | 0 | 0 |
| tools/cmdmatrix | 266 | 266 | 0 | 0 |
| samples/11_ai | 264 | 264 | 0 | 0 |
| samples/12_ring3 | 247 | 247 | 0 | 0 |
| samples/24_locality | 245 | 245 | 0 | 0 |
| samples/21_honest_degraded | 241 | 241 | 0 | 0 |
| samples/26_ark_backend | 224 | 224 | 0 | 0 |
| samples/23_durable | 222 | 222 | 0 | 0 |
| samples/19_dynamic_id | 217 | 217 | 0 | 0 |
| samples/34_twolayer | 217 | 217 | 0 | 0 |
| samples/05_time | 180 | 180 | 0 | 0 |
| tests/vendor | 173 | 173 | 0 | 0 |
| samples/20_closed_loop | 154 | 154 | 0 | 0 |
| include | 150 | 150 | 0 | 0 |
| samples/44_persist | 147 | 147 | 0 | 0 |
| samples/09_ai | 141 | 141 | 0 | 0 |
| samples/15_reflex | 140 | 140 | 0 | 0 |
| samples/14_genome | 131 | 131 | 0 | 0 |
| samples/45_nocentral_boot | 130 | 130 | 0 | 0 |
| samples/33_ark_aarch64 | 127 | 127 | 0 | 0 |
| samples/04_memory | 124 | 124 | 0 | 0 |
| samples/31_ark_baremetal | 122 | 122 | 0 | 0 |
| samples/40_i18n_manifesto | 121 | 121 | 0 | 0 |
| tests/modver | 118 | 118 | 0 | 0 |
| samples/18_breathing | 115 | 115 | 0 | 0 |
| tools | 112 | 112 | 0 | 0 |
| samples/43_dur_honest | 87 | 87 | 0 | 0 |
| samples/lib | 85 | 85 | 0 | 0 |
| include/kernel | 70 | 70 | 0 | 0 |
| (root) | 41 | 41 | 0 | 0 |
| android/gradle | 7 | 7 | 0 | 0 |
| boot | 3 | 3 | 0 | 0 |
| **total** | 332236 | 332123 | 113 | 0 |
