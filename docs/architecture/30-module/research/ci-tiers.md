# CI を 3 段に分ける案（ROADMAP 0-16、設計メモ）

2026-12-24、#60 の 3。実装はまだ。数字は 18742e94 の run 51339151566（54 ジョブ、全部緑、始めから終わりまで 162 分）の 1 回だけ。

## 1. なぜ赤が遅いか

- **速い試験は今も数分で終わっている。遅いのは待ち行列と判定**: ci.yml の `concurrency` は枝ごとに 1 本＝前の run が終わるまで次の commit は 1 つも始まらない。`pkernel-promote.py` は run の `completed` を待って判定する（110 行）
- 162 分を決めているのは 2 ジョブ: `n2-negatives` 156 分（うち [ark-rec] の陰性 74 分）と `ump-x86_64` 134 分（75 step が直列）。ThinkPad の 15 ジョブは直列で合計 57 分

## 2. 3 つの段

1. **速い段**: 別の workflow（ci-fast.yml）で自分の `concurrency` を持つ。feat/next への push のたびに走り、赤なら起動役が知らせる。**promote の条件にはしない**。ci.yml から何も抜かない（同じ試験が 2 回走る）
2. **全部の段**: 今の ci.yml の 54 ジョブそのまま。promote の条件も今のまま
3. **夜の段**: 今 CI に無い試験だけ。結果は記録し、赤は台帳へ。promote は止めない

## 3. 54 ジョブの割り当て（分）

- **速い段にも入れる 16**（GitHub の機械で 2 分以下）: `vendor-patch-inventory` 0.1・`command-matrix` 0.1・`depth-sabotage-red` 0.3・`windows-durable` 0.3・`relay-tests` 0.4・`scaling-agg-stub-red` 0.6・`parity` 0.7・`conscience-stub-red` 0.7・`frontier-sabotage-red` 0.7・`windows-pe-build` 1.0・`bare-metal` 1.0・`distributed-samples-localhost-2` 1.4・`sanitizer-build` 1.5・`distributed-moe` 1.5・`android-apk-build` 1.5・`st-merge` 1.9
- **一部だけ速い段にも 2**: `script-modes` 速い段は最初の静的検査だけ（自己試験は全部の段）、`ump-x86_64` 速い段はビルドと最初の自己テストだけ（実測 0.4＋2.7 分）
- **全部の段だけ・GitHub 21**: `android-emulator-smoke` 3.0・`depth-deliberation` 4.3・`llm-engine-certs` 4.6・`st-quant` 5.1・`ump-aarch64-cross` 5.2・`crown-text-identity` 6.4・`mc2-and-smp1` 8.3・`rng0-regression-monitor` 8.9・`distributed-samples-localhost-3` 9.9・`distributed-samples-localhost` 12.5・`smp-autodetect` 15.9・`llm-kv-equivalence` 16.6・`stop-student` 22.7・`consent-dom-cert` 25.1・`shipped-llm-certs` 25.3・`stop-swarm` 41.1・`connect-anywhere-certs` 52.5・`unbounded-n` 58.0・`tk-conform-bare` 63.0・`generation-survives` 71.8・`n2-negatives` 156.0
- **全部の段だけ・ThinkPad 15**: `depth-deliberation-live` 1.2・`survival-loop` 2.0・`parallel-infer-live` 2.2・`shared-mind-live` 2.8・`plural-protect-live` 2.9・`twolayer-couple-live` 2.9・`one-mind-live` 3.0・`composite-loop` 3.0・`protect-loop-live` 3.1・`belief-revision-live` 3.6・`ark-crash-fuzzer` 3.7・`pull-teach-live` 4.0・`collective-learn-live` 4.4・`ring3-survival` 6.5・`killchurn-x86` 11.9

夜の段の候補（ci.yml に名前が無い）: `run_fleet_live.sh`（64 台）・`run_knowledge_survival.sh`・`run_mind_gen0_b.sh`・`run_swarm_demo.sh`・`run_survival_bench.sh`、できたら 1-10・3-8a。研究の合否が赤のままの物（賢い合体など）は入れない。

## 4. 合否（作る前に固定）

- T1 構文の誤りを 1 つ入れた枝で、前の run が走行中でも 15 分以内に速い段が赤
- T2 ci.yml のジョブは 54 のまま、速い段の試験はどれも ci.yml にもある（機械で照合、1 つ外すと赤）
- T3 速い段だけ緑で全部の段が赤の commit は promote されない

## 5. 限界と次

- 162 分そのものは縮まない。縮めるなら上の 2 ジョブを分ける（見込み 80 分前後、GitHub の同時実行の上限は未確認）。ジョブが増えると README 3 か国語の数も動く
- 夜の段を ThinkPad に置くと、全部の段・夜間開発・1-9 とぶつかる。大きな台数は機体が空いた時だけ
