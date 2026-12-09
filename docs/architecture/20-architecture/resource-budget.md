# 資源の予算（ROADMAP 0-5、設計メモ）
<!-- vmodel rung: PARTIAL -->
<!-- vmodel certs: `[selfc-rlimit]` -->

## 追記（同じ回、`feat/selfc-rlimit-cert`）: 次の一手の 1 を作った
- `selfc rlimit`（arch/linux/selfc.c）: 3 つの腕。cpu＝回り続けるユニット、cert だけ予算を 1 秒に（`selfc_sup_set_cpu_budget`）→ 刈られて termsig 9（cur==max なので Linux は SIGXCPU でなく SIGKILL を送る＝測って分かった）。fsize＝生の syscall で /tmp に 1 バイト → SIGXFSZ（25）。as＝生の mmap 128 MiB → exit 12（ENOMEM）。fsize・as は API の表を**わざと迂回**する（リンクの境界をすり抜けても資源の境界が効くことを見る）。x86_64 の inline asm なので他の host では SKIP
- 実測（使い捨て容器、libtcc 入り）: 緑 2/2、`-DSELFC_NO_RLIMIT` で 3 腕とも赤（cpu は 6 秒で刈られない、fsize・as は exit 0）、既存の `selfc test` の 4 門は緑のまま。CI の selfc の手順に `[selfc-rlimit] ALL PASS` の grep を足した（陰性は CI に無い）
- まだ試験の無いもの: fd を閉じること、代理の 1 秒の待ち、x86_64 以外

2026-12-10、無人の回（1210-0540）。外部レビュー v5 の §21・§53 への答え。**コードは変えていない**。

## 考え方
- 能力（capability）を2つに分ける: **何ができるか**（API の能力。selfc なら LOG・KDDS の pub/sub・p-fs の読み書きを代理の呼び出しで渡す）と、**どれだけできるか**（資源の予算）
- 予算は「信頼しない側」にだけ強制する。ring0・カーネルのタスクは**記録だけ**（止めると系が壊れうる。cpu-budget.md の段階2と同じ線引き）
- 予算を超えたときの扱いは1つにそろえる: 終わらせて heal／supervisor の経路で起こし直す。何度も死ぬなら諦める（selfc は SELFC_MAX_DEATHS 5、間隔は 200ms から倍々）

## 今あるもの（現物、2026-12-10 の master b53513c3）
| 資源 | どこで | 値 | 試験 |
|---|---|---|---|
| CPU（子プロセス） | arch/linux/selfc_proc.c 270行 RLIMIT_CPU | 30 秒 | **無し** |
| アドレス空間 | 同 271行 RLIMIT_AS | 64 MiB | **無し** |
| ファイルの書き込み | 同 272行 RLIMIT_FSIZE | 0 | **無し** |
| core | 同 273行 RLIMIT_CORE | 0 | **無し** |
| ファイル記述子 | 同 252〜263行 close_range（wire の fd 3 だけ残す） | RLIMIT_NOFILE は**付けていない** | **無し** |
| 代理の呼び出しの待ち | 同 277〜280行 SO_RCVTIMEO | 1 秒 | **無し** |
| ログの量 | SELFC_LOG_RATE_MS | 50ms に1行 | 未確認 |
| タスクの走りすぎ（ベアメタル x86） | cpu-budget.md（T18、`run_cpu_budget.sh`） | 2000ms、記録だけ | あり（陰性コントロールつき） |

- tests・tools・.github を `RLIMIT|rlimit|AS_MIB|SIGXCPU` で探して0件（2026-12-10）。**selfc の資源の境界は書いてあるだけで、壊れても赤にならない**
- 食い違い: selfc-ring3.md 204〜205行は「RLIMIT_NOFILE minimal」と書くが、コードは付けていない（266行の注に理由: close_range で足りる、低すぎると残す fd が壊れる）。文書の方を直すのが筋（このメモでは触らない）
- 通信の予算（「network=topic-only」）は API の能力の側で実現している（子は relay の socket を持たず、KDDS は代理経由だけ）。量の予算は無い

## 次の一手（順番）
1. **試験を先に**（crown 不変、hosted だけ）: selfc の子に「30秒を超えて回る」「64MiB を超えて取る」「ファイルに書く」「fd 4 を開いて書く」の4つの腕。期待はそれぞれ SIGXCPU／確保の失敗／EFBIG（SIGXFSZ）／EBADF。陰性コントロールは `-DSELFC_NO_RLIMIT`（試験用のマクロで setrlimit を外す）で4腕とも赤。CPU の腕は 30 秒待てないので、cert のときだけ予算を下げる口（probation と同じ `selfc_sup_set_*` の形）を作る。出荷の既定値は弱めない
2. 文書の食い違い（NOFILE）を直す
3. 予算の表を1か所（このファイル）に集め、cpu-budget.md と selfc-ring3.md からはここを指す。数値の正本はコードの #define のまま
4. 量の予算（KDDS の pub の回数、p-fs の書き込みのバイト数）は、困った実例が出てから。今は作らない

## しないこと
- ring0 に罰を与えること
- 予算の値の変更（測る根拠が無い）
