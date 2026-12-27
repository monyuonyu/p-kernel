# V-MODEL — the design↔verification spine of p-kernel

> **全体構造はこの一枚。全doc索引は [INDEX.md](INDEX.md)。読み筋（概念地図）は
> [README.md](README.md)。OPEN gap の正本は [gap-ledger.md](gap-ledger.md)。**

The V-model has two arms joined rung by rung:

- **left arm = design**, descending: なぜ (L0) → 要件 (L1) → アーキテクチャ (L2) → 詳細設計 (L3).
- **right arm = verification**, ascending: モジュール試験 → 統合 → システム → 受入.

The load-bearing idea of this file: **the horizontal rungs are not a foreign
template — they are exactly the ethos this project already runs on.** p-kernel's
rule has always been *"every design claim has a falsifiable cert"* — the
[gap-ledger](gap-ledger.md), the `[live]` / `[in-proc]` verification tiers, and CI
enforcement. So the V just makes explicit what was already true:

> **A design doc with a corresponding cert = a closed rung. A design doc with NO
> cert = a broken rung = a gap.** The correspondence table below is that check,
> made visible for every doc.

```
 LEFT ARM (design)                                          RIGHT ARM (verify)
 =================                                          ==================

 L0  00-concept/     なぜ / CONOPS  ───────────────────►  受入: the whole right
      survival-network.md  (思想の核・逐語)                  arm IS its acceptance

 L1   10-requirements/  システム要件 ──────────────────►  システム試験
       compatibility / compat-migration-chain            [migrate-forward], signed-OTA

 L2    20-architecture/  アーキテクチャ ────────────────►  統合試験  40-verify/
        regions reflex-* p-fs lookup federation          composite-scenarios.md
        survival-loop inference-engine …                 composite-loop, *-live jobs

 L3     30-module/  詳細設計 ─────────────────────────►  モジュール試験
         living-mind galaxy persistence genome           [dmn-*] [galaxy-*] [persist-*]
         ark-profile interoception relay-ha …            [ark-*] [survival-l0] …
          \                                             /
           \___________  code + CI  __________________/
                   (arch/common, .github/workflows/ci.yml)

 ── OUTSIDE THE CLASSIC V ────────────────────────────────────────────────────
 50-evolution/  ring3-core selfc-ring3 self-compile   →  ring3-survival, [selfc-*]
   the V that RUNS ON ITSELF (runtime self-modification; see §OUTSIDE THE V)
```

## Level definitions

| level (dir) | V-arm role | one line |
|---|---|---|
| `00-concept/` | **L0** left, top | なぜ作るか / mission-of-the-mission (CONOPS). The 逐語 thought core. |
| `10-requirements/` | **L1** left | system requirements = strategy & invariants written as requirements. |
| `20-architecture/` | **L2** left | high-level structure: what the organs are and how they compose. |
| `30-module/` | **L3** left, bottom | per-subsystem mechanism (詳細設計). |
| `40-verify/` | **right arm** | integration / system / acceptance *scenario* docs — the horizontal partner of L2/L3. |
| `50-evolution/` | **outside V** | runtime self-modification: the system re-runs its own V while alive. |
| _(root)_ | **meta** | README / INDEX / **this file** / gap-ledger / BACKLOG / review — the spine & ledgers, not rungs. |
| `archive/` | **spiral** | earlier turns of the V (年輪) — frozen, not re-filed. |

Cross-level notes (docs that span rungs, filed at their PRIMARY level):

- `survival-loop.md` (L2) is also the closest thing to a system-integration doc; its
  right-arm partner lives partly in `40-verify/composite-scenarios.md`.
- `survival-g38-impl-plan.md` (L3) is the impl bridge from `reflex-action.md` (L2)
  down to the `[g38-*]` certs; `reflex-action.md` itself is filed at L2 as the
  行動 axis of the reflex/deliberation architecture.
- `student-blob-transport.md` (L3) is the transport mechanism under
  `special-structure-mind.md` (L3, SS-3).
- `r3-model-widening.md` (L2) is a *rationale* 年輪 answered by `living-mind.md` (L3)
  capacity work — a design argument, not a mechanism with its own cert.

---

## The design↔verification correspondence table (the rungs)

Each design doc → its cert (CI job / self-test tag / live job). Rung status:

- **✓ CLOSED** — a dedicated cert exercises the design claim (tier per
  [gap-ledger.md](gap-ledger.md): `[live]` ≥2 processes+kill, `[in-proc]` real
  code in one process).
- **◐ PARTIAL** — an early slice is certed; later slices are design-only (the gap
  to the strong form is the open rung).
- **○ OPEN** — a design doc with **no corresponding cert yet** (a broken rung).
- **N/A** — a CONOPS / survey / rationale doc where a single cert is not the right
  instrument (the whole right arm, or a future mechanism, verifies it).

> Certs harvested from `.github/workflows/ci.yml` tags/jobs, the gap-ledger Closed
> epitaphs, and the `docs/architecture/*` back-references in the code. This is the
> map, not a re-run; the canonical PASS/FAIL is CI + gap-ledger.

### L1 — 10-requirements/

| doc | design claim | cert | rung |
|---|---|---|---|
| compatibility.md | old & new nodes don't split (generational succession) | `[migrate-forward]` (compat migration-chain) | ✓ CLOSED |
| compat-migration-chain-plan.md | per-version migration chain + signed-OTA gate | `[migrate-forward]` + `[sign-*]` | ✓ CLOSED |
| vendor-patch-inventory.md | enumerate local patches on the vendored `kernel/mtkernel3/` tree so a swap that drops one goes red | `tests/vendor/check_local_patches.sh` (non-blocking CI job) | ◐ PARTIAL — positive control confirmed on CI (2026-09-05); negative control (a broken-anchor branch pushed to GitHub Actions) still unverified there |

### L2 — 20-architecture/

| doc | design claim | cert | rung |
|---|---|---|---|
| regions.md | latency-clustered regions, locality-MoE, capacity(N) | `[capacity-score]`, `[g13-arrival]`, `[g23-ceiling]`; live `parallel-infer-live` | ✓ CLOSED |
| reflex-deliberation.md | two-layer time-constant split (no oscillation) | `[moe-twolayer]` `[moe-osc]`; live `twolayer-couple-live` | ✓ CLOSED |
| reflex-action.md | inference class → real local defense (G38 coupling) | `[g38-confidence-live]` `[g38-learning-improves-guarding]` `[g38-guard-feeds-learning]` `[g33-controlled]` | ✓ CLOSED |
| p-fs.md | content-addressed, gossip-replicated, DAG FS | `[pfs]` `[pfs-durswallow]` `[pfs-dagrefs]` `[hrw]` | ✓ CLOSED |
| decentralized-lookup.md | no-central location lookup (HRW + WANT gossip) | `[hrw]` `[hrw-l1]` (L0/L1) | ◐ PARTIAL — L2/L3 (full gossip/world-table) design-only |
| inference-engine.md | own GGUF loader + quantized matmul | `shipped-llm-certs` `[result]` (gguf/qmatmul/tokenizer) | ✓ CLOSED |
| memory-thought.md | forward pass reads p-fs (memory→thought wiring) | — (covered indirectly by `[persist-mind]`; no dedicated cert) | ○ OPEN |
| survival-loop.md | interocept+gate+worldmap+hibernate+death as one loop | `[survival-l0]` `[survival-l1]`; live `survival-loop` | ✓ CLOSED (L0/L1; L2–L4 design) |
| federation.md | hierarchical bridge past the 32-node wall | `[g23-ceiling]` (ceiling→64); discovery-mesh live | ◐ PARTIAL — F1–F3 design-only |
| connect-anywhere.md | heartbeat + UDP↔TCP fallback connectivity | `connect-anywhere-certs`: heartbeat, autofallback | ✓ CLOSED |
| p2p-overlay.md | central-less mesh + supernode forwarding | `[mesh-discovery]` (live), autopromote | ◐ PARTIAL — NAT traversal design-only |
| closed-loop.md | join green parts into one negative-feedback loop | `composite-loop` (`22_composite`), `20_closed_loop` | ✓ CLOSED |
| r3-nontrivial-thought.md | in-context real learning (not a toy) | `[r3-incontext-gradcheck]` `[r3-incontext-learned]` `[r3-incontext-handif]` `[r3-incontext-frozen]` | ✓ CLOSED |
| r3-model-widening.md | widen the net so distribution becomes necessary | — (年輪 rationale; realized via `[lang-capacity-v2]` in living-mind) | N/A rationale |
| base-model-survey.md | which OSS base to borrow (branch A2 study) | — (survey; no mechanism to cert) | N/A survey |
| moe-distillation-survey.md | borrow vs distill own MoE (study) | — (survey) | N/A survey |
| native-student.md | a brain sized to the vessel, grown from a baby | `shipped-llm-certs` (student); NS-1 `student_test.c` | ✓ CLOSED |
| full-smp-plan.md | SMP the kernel without splitting the mind (②.0–②.2) | `smp-autodetect` (`[smp-autodetect]`, run_smp0.sh) | ✓ CLOSED (②.0–②.2; ②.3 roadmap) |
| scaling-law.md | honest decomposition of "bigger N = smarter": breadth/resilience/throughput scale, per-thought depth does not (ensemble designed) | `[scaling-*]` | ◐ PARTIAL — ensemble mechanism designed, not fully certed |
| web-os.md | a human-facing Web OS served from the node, chat-format galaxy | — | ○ OPEN |
| command-parity.md | one command table across the 6 targets (inbox #4) | `command-matrix` (generated table vs the shells' sources) | ◐ PARTIAL — stage 0 (visibility) only; one ledger / filling the gaps / the add-a-command gate are design |

### L3 — 30-module/

| doc | design claim | cert | rung |
|---|---|---|---|
| living-mind.md | continuously-taught ownerless mind (LM-1..11) | `[dmn-*]` `[handoff-*]` `[stream-*]` `[lang-*]` `[salience-*]` `[self-*]` `[onemind-*]` `[wmerge-*]` | ✓ CLOSED |
| living-mind-lm12-belief-revision.md | revise a consolidated belief via the same DMN sleep path (displace + Path E propagate) | `[rev-*]` (`mind revise`) | ✓ CLOSED |
| living-mind-lm13-forgetting.md | full fact-queue forgets the least earned-salient fact | `[forget-*]` (`mind forget`) | ✓ CLOSED |
| living-mind-lm14-curiosity.md | remembers what it was asked but didn't know (want-table), converts to precious once taught | `[curio-*]` (`mind curious`) | ✓ CLOSED |
| living-mind-lm15-pullteach.md | the mind ASKs the region for a missing key; holder re-teaches | `[pull-*]`; `pull-teach-live` | ✓ CLOSED |
| frontier-mouth.md | ownerless mind's optional socket onto stronger brains (CONSULT/TEACH; borrowed voice, conscience-gated, never writes self) | `[frontier-*]`/`[teach-prov]` | ✓ CLOSED |
| depth_iq_path_design.md | depth (IQ) from COMPUTE not headcount — reflex drafts searched/verified, winners amortized into weights via sleep (DLB) | `[depth-*]` (`run_depth.sh`) | ✓ CLOSED |
| scale-wall-c1.md | first rung of "real conversation" — context carry for told facts (RoPE + window 256) | `[ctx-carry]` (`run_ctxcarry.sh`) | ✓ CLOSED |
| conscience.md | 良心 — the immutable ethics floor, four-chokepoint gate on every emission path | `[law-*]`/`[conscience-*]` | ✓ CLOSED |
| survival-recip.md | §7 recipient-side recip mutual-aid gate (pair of gacc) | `[recip-*]` (not implemented) | DECLINED 2026-07-04 — mk_pino chose pure altruism (no self-defense); design kept as a historical stratum, not a rung to close |
| ark-profile.md | human-chapter autobiography + i18n | `[ark-consent]` `[ark-profile]` `[ark-provenance]` `[i18n-manifesto]` | ✓ CLOSED |
| galaxy.md | per-node observation window | `[galaxy-serve]` `[galaxy-events]` `[galaxy-teach]` | ✓ CLOSED |
| persistence.md | the ark that does not forget (durable layer) | `[persist-identity]` `[persist-mind]` `[persist-mind-stale]` | ✓ CLOSED |
| genome.md | empty node germinates a full cell from gossip | `14_genome` (CI kill test) | ✓ CLOSED |
| survival-fs.md | ARK FS: content-addressed durable backend | `ark-crash-fuzzer`; `23_durable`; `arkfs-audit.md` | ✓ CLOSED |
| sfs-versions.md | /shared: a version goes only when somebody who saw it replaced or deleted it; its number decides which copy is shown, the others lie in /shared/old | `[sfs-ver]` `[sfs-par]` `[sfs-all]` (`run_sfs_ver.sh`), `[sfs-live]` (`run_sfs_live.sh`) | ◐ PARTIAL — host tests and two or three nodes on QEMU in CI; no real disk |
| replica-marks.md | topics: a number per making and a list of seen numbers instead of delete marks; what was deleted stays deleted, what a node merely lacks is not deleted | `[replica-marks]` (`run_replica_marks.sh`), `[replica-live]` (`run_replica_live.sh`) | ◐ PARTIAL (bare AArch64 run once in a mixed group, not in CI; no hardware) |
| relay-ha.md | multiple relays, central-less failover | `relay-tests` (6 scenarios), `[drpc-oob]` | ✓ CLOSED |
| supernode-autopromote.md | measured-fitness supernode promotion (N-2d) | `connect-anywhere-certs`: autopromote | ✓ CLOSED |
| conversational-teaching.md | a live teacher node educates the child over the wire | `[teach-arrival]` `[teach-live]` `[teach-consolidated]` | ✓ CLOSED (live) |
| death-piercing.md | swarm answers even if inference dies mid-flight | live `survival-loop` (`13_survival_loop`) | ✓ CLOSED (live) |
| fault-recovery.md | task isolation + respawn from p-fs weights | live `survival-loop`; KILL-CHURN cured | ✓ CLOSED (live) |
| r3b-breathing-params.md | breathing params = expert specialization | `18_breathing` | ✓ CLOSED |
| special-structure-mind.md | fleet-scale sparse cross-node unified mind | `[expert-growth-preserves]` (SS-4); SS-1..6 live | ◐ PARTIAL — SS-7 design-only |
| distributed_moe_design.md | DMOE-A — bank experts sharded onto HRW owners + replicated router row, so capacity actually grows with fleet N (SS-5/SS-6 successor) | `[dmoe-*]` (`distributed-moe` CI job), 15/15 in-proc PASS incl. anti-theater falsifiers | ◐ PARTIAL — multi-process `[live]` relay rows + aarch64 cross-arch determinism diff NOT wired; bank-SERVE and rehome-repair deferred (per ci.yml FOLLOW-UP) |
| windows-pe-port.md | native Windows (mingw-w64 PE) P1 console boot — Fiber dispatcher, cooperative scheduler, LLP64 pointer fix | `windows-pe-build` (cross-compile + PE32+ assertion, BLOCKING since 2026-07-12) | ◐ PARTIAL — build gate only; no runtime/console-boot verification exists (no wine smoke, no self-hosted-Windows job) |
| student-blob-transport.md | variable-length student blob transport (SS-3) | `run_ss3_blob.sh` (`student_blob_test.c`) | ✓ CLOSED (in-proc) |
| survival-g38-impl-plan.md | §7/G38 distributed-gating wiring plan | `[g38-*]` (realized) | ✓ CLOSED |
| interoception.md | node "pain" onto one `S_n` bus | `[survival-l0]` STATE bus (Slice-1) | ◐ PARTIAL — Slice-2 apoptosis design-only |
| device-capacity.md | modulate load by device capability | `[device-fit]` (DEVFIT-1 mind-sizing) + falsifier | ◐ PARTIAL — tier/continuous modulation design-only |
| dynamic-id.md | churn-tolerant node-id | `[swim-incarn]` (relay lease) | ◐ PARTIAL — full P2P id design-only |
| self-access.md | a node touches its own body (read-only slice) | — (first slice; no dedicated CI cert) | ○ OPEN |
| self-access-design.md | full self-access design — inner-body sense + grown organs (MCP inverted, R0→R2, branch pending mk_pino) | — | ○ OPEN |
| gpu-compute.md | run the mind's math on device GPU (Vulkan) | — (matmul backend shipped; mind-integration uncerted) | ○ OPEN |
| gpu-3-wiring.md | wire Vulkan matmul into the mind | — (audit verdict: DEFER implementation) | ○ OPEN (deferred) |
| webd-user-space.md | move the web server out of the substrate | — (Slice A partial; no cert) | ○ OPEN |
| living-body-inspector.md | wire star organs to REAL vitals (HONEST-GLOW) | — (via galaxy certs; no dedicated inspector cert) | ○ OPEN |
| n1-lan-direct-plan.md | relay-less auto-mesh on same WiFi | — (design plan; LAN-direct transport uncerted) | ○ OPEN |
| cpu-budget.md | a task that runs 2 s without a switch is logged (stage 1), ring3 over-budget handling (stage 2) | `run_cpu_budget.sh` (5 arms in `rng0-regression-monitor`) | ◐ PARTIAL — stage 1 (log only); stage 2 design |
| dmn-netstall.md | the DMN distill does not stall hosted net_task over 100 ms (gap-ledger DMN-NETSTALL) | `run_dmn_netstall.sh` (g1-g3) `run_dns_e1.sh` (the detection's teeth) | ◐ PARTIAL — test red before, the fix green 2/2 with the negative red (audit-281 merged, limited: a crowded 12-node rowfull still stalls); the detection's teeth: run_dns_e1.sh, -DDNS_NC_NO_DETECT = heap-use-after-free (DNS-E1, audit-282 passed: three auditor breaks red) |
| mind-conflicts.md | a revised belief keeps the loser readable (1-3a); one stamp rule everywhere (1-3b); history to newcomers (1-3c) | `run_mind_conflicts.sh` (`ump-x86_64`), `[mind-conflicts]` | ◐ PARTIAL — 1-3a and 1-3b on master; 1-3c design |
| held-independence.md | the held text used to judge learning shares no 16-byte run with the training windows (0-12); B1: bits per byte on an independent held text never used to pick weights | `run_held_indep.sh`, `[held-indep]`, `run_b1_held.sh`, `[b1-held]` | ◐ PARTIAL — check, one split and B1 for S in CI (llm-engine-certs); B1 for M/L and in the hosted `student` not yet |
| mind-explain.md | `mind explain <key>` reads why the mind holds a belief, and changes nothing (1-4, first command); `mind provenance` lists every held fact with its teacher, read-only (2026-10-06) | `run_mind_explain.sh`, `run_mind_provenance.sh` (`ump-x86_64`), `[mind-explain]`, `[mind-prov]` | ✓ CLOSED — `mind history` is a separate 1-4 item (no event log yet), not a claim of this doc |
| android-always-on.md | always-on participation on Android 15/16: specialUse FGS, charging-only default, notification fallback for resume (inbox #7-1) | — (design memo; nothing built yet) | ○ OPEN |
| kdds-queue.md | kdds keeps a topic's unread messages for kdds_sub_next (R-KDDSQ), stage 1 hosted only | `[kdds-queue]` | ◐ PARTIAL — the hosted cert is green; no reader uses kdds_sub_next yet, bare not yet |
| ark-entry.md | the ark's entry v1 (one person can use it): a nameless version chain per record, an index that adds levels, write order, per-record visibility and learning consent, encryption before leaving the node, the heir named from the first version; pass/fail E1.. fixed before the build | — (design memo, audit-134; nothing built yet, the build starts in December) | ○ OPEN |
| ark-moment-card.md | the shareable moment (overall rule 10): B tells A once that A's fact answered a question (mind/used), A keeps the first moment per fact (no counts), a card the person may share; pass/fail M1..M7 and three negatives fixed before the build | — (design memo, audit-207; nothing built yet) | ○ OPEN |
| ark-handover.md | the ark's entry v1.1: handing "to the heir" records on (Shamir k-of-n shares wrapped to region members, the heir's claim, a waiting period cancelled by any new signed version, re-sharing while the owner lives, the limits that cannot be removed); pass/fail H1..H5 fixed before the build | — (design memo, nothing built yet, after v1's E3) | ○ OPEN |
| mind-gen0-b.md | partition + heal + newcomer: no learning lost, one answer, provenance, losers kept, no resurrection (E1–E5 fixed first) | `run_mind_gen0_b.sh` (manual, not in CI) | ○ OPEN — E1 and E4 red by the pre-registered expectations |
| swarm-leave.md | rule 9 S1: `leave` removes every p-fs block whose origin is not this node, the weights files and the ark files kept for other people, and keeps the node off the net until `join`; while left, foreign blocks are refused and swept again at the next start; the owner's own blocks stay, blocks of unknown origin are moved aside; flat blocks keep their origin across a restart (.org) | [swarm-leave] (tests/host/run_swarm_leave.sh, L1-L7c and eight falsifiers) | ◐ PARTIAL — flat store only (the ARK image has no origins), one node in-proc (no [live] with a real swarm), the weights in RAM until the restart, lessons that came over the net stay on disk (LEAVE-NET-LESSONS) |
| swarm-stop.md | rule 9 S2: a stop command signed by a key in the console-filled stop table stops the node; unknown key, changed byte, replay, empty table refused (stage 1, in-proc); the console's `stop` and the hosted shell refusing `mind teach` while stopped (stage 2a); galaxy POST /teach refusing while stopped (stage 2b); teaches arriving from the network refused while stopped (stage 2c) | [swarm-stop] (hosted shell: tkconf stop), [stop-console] (tests/host/run_stop_console.sh), [stop-galaxy] (tests/host/run_stop_galaxy.sh), [stop-net] (tests/host/run_stop_net_teach.sh), [stop-cradle] (tests/host/run_stop_cradle.sh), [stop-student] (tests/host/run_stop_student.sh) | ◐ PARTIAL — the shell's `mind teach`, galaxy POST /teach and network teaches obey; the mind's own learning and weight sends do not yet; no forwarding, no [live] |
| perm-stage.md | ROADMAP 2-1 first cut: `perm` reads the eight levels (L0 observe .. L7 os) from a hand-declared table of paths and the gates the code obeys now (stop, net, web, shield, libtcc, two env vars); a change of the allowed set is appended to self/lin (kind 8) and `perm history` reads it back | [perm-stage] (tests/host/run_perm_stage.sh, p1-p5, two falsifiers) | ◐ PARTIAL — reads only, refuses nothing; the table is by hand (2-8m checks it later); only stop vs L1 is checked against behaviour; hosted only |
| knowledge-survival.md | 1-8 small version: kill a fraction of an 8-node region, the facts taught before still answered / held by the survivors, against R1 / R3 baselines (expectations fixed first) | `run_knowledge_survival.sh` (manual, not in CI) | ◐ PARTIAL — harness on master (audit-51); S3/S4/V3 compare R1 as "any", not its mean (weak); not in CI |
| conversation.md | escape the vocabulary cage (strategy branch) | — (strategy exploration) | N/A exploration |

### 40-verify/ (right arm)

| doc | role | cert | rung |
|---|---|---|---|
| composite-scenarios.md | integration scenarios closing the survival loop | `composite-loop` (`22_composite`), audit G19 | ✓ CLOSED |

### 50-evolution/ (outside the classic V)

| doc | design claim | cert | rung |
|---|---|---|---|
| ring3-core.md | move the self-modifying core to ring3/EL0 | `ring3-survival`: `[iso-userptr]` `[ring3-survival]` `[ring3-mind]` `[dproc-teardown]` `[fpu-ctx]` | ◐ PARTIAL — inference path certed; training modules design |
| resource-budget.md | one notion of "how much" for untrusted code; the germ's RLIMIT boundary is tested | `[selfc-rlimit]` (cpu/fsize/as; the no-rlimit build turns all three red) | ◐ PARTIAL — fd closing, the 1 s proxy wait and non-x86_64 hosts untested |
| selfc-ring3.md | self-built unit inside the immune boundary | `[selfc-isolated]` `[selfc-rollback]` `[selfc-lineage]` | ✓ CLOSED |
| self-compile.md | self-compile (selfc) first milestone | `[selfc-isolated]` `[selfc-rollback]` `[selfc-lineage]` | ✓ CLOSED |
| migration-succession.md | a mind carries identity + knowledge across an arch gap without dying (generational succession, v1) | `[generation-survives]`/`[gen-floor-invariant]` | ✓ CLOSED |

### L0 — 00-concept/

`survival-network.md` is the CONOPS (なぜ). It has no single cert; its acceptance
test is **the entire right arm** — every `-live` kill test and every closed rung
above is a piece of its verification. This is the top-of-V ⇄ acceptance rung.

---

## Rung tally (the finding)

> **2026-09-05 re-tally (unattended routine, mechanical only).** The 2026-07-01 count below was
> frozen before 13 docs that already exist and are already in [[INDEX.md]] (LM-12..15, conscience,
> depth_iq_path_design, frontier-mouth, scale-wall-c1, migration-succession, scaling-law,
> self-access-design, web-os, survival-recip) ever got a row here, plus `vendor-patch-inventory.md`
> (new 2026-09-03). Rows were transcribed from INDEX.md's own V/cert/tier columns, not re-derived —
> this pass did not re-run or re-verify any of those certs, it only closed the INDEX↔V-MODEL gap.
> Counted by script over every `| doc.md | ... | rung |` row in this file.
>
> **2026-09-05, same day, second pass (unattended routine):** `distributed_moe_design.md` and
> `windows-pe-port.md` were backfilled (see those docs' own "how this doc was written" notes —
> commit body + ci.yml comments only, no source re-read, no fresh audit) and given rows above.
> Both are marked ◐ PARTIAL, not ✓ CLOSED: DMOE-A's cert is real and green but the commit's own
> ci.yml FOLLOW-UP comment says the multi-process `[live]` relay rows and the cross-arch
> determinism diff are not wired; the Windows port's cert proves the cross-compile only, with no
> runtime/console-boot verification anywhere. This closes the "cert-ahead-of-design" gap the
> 2026-09-05 addendum below flagged a few hours earlier — but it does not create a false CLOSED;
> the honest state is a design doc that now exists, pointing at a cert that is still short of the
> mechanism's full claim.

> **2026-10-04: the table is now checked by machine** (`tests/ci/check_vmodel.py`, ROADMAP 0-7,
> first slice): every design doc needs a row, every row's doc must exist, a CLOSED/PARTIAL row must
> cite a cert that exists in the code / tests / ci.yml, OPEN may only go down, and the counts below
> must match the rows. Its first run found four docs written since 09-05 with no row
> (command-parity, cpu-budget, mind-conflicts, mind-gen0-b); they were added (3 PARTIAL, 1 OPEN).
> After audit-20 (FAIL: `ump`, `[s]` and a deleted tally line all stayed green) a name must match a
> ci.yml job / step / whole token or a file name, a tag must appear whole and be 3+ characters, and
> all five tally lines must exist. Two docs merged since then got rows: mind-explain (CLOSED) and
> android-always-on (OPEN, a design memo for an unbuilt item — OPEN_MAX 10 → 11, reason in the script).
>
> **2026-10-11, second slice: each design doc carries its own rung and certs** in two comment lines
> right under its title (`<!-- vmodel rung: … -->`, `<!-- vmodel certs: … -->`). The check goes red
> when a doc has none, or when the head and this table disagree on the rung or on the set of
> `[tag]` / `` `name` `` tokens (the free text of the cert cell is not compared). Change both in the
> same commit. A bare file name that more than one file has (`run.sh`) no longer proves a cert; write
> the path. `check_vmodel.py --migrate` copies a row into a doc that has no head yet.

Of the **73** hot docs (excluding the L0 CONOPS which the whole right arm verifies):

| rung | count | which |
|---|---|---|
| **✓ CLOSED** (design↔cert complete) | **40** | most of L1/L2/L3 + verify + evolution (mind-explain added 2026-10-04) |
| **◐ PARTIAL** (early slice certed, later slices design-only) | **25** | replica-marks, resource-budget, vendor-patch-inventory, decentralized-lookup, federation, p2p-overlay, scaling-law, command-parity, special-structure-mind, interoception, device-capacity, dynamic-id, ring3-core, distributed_moe_design, windows-pe-port, cpu-budget, mind-conflicts, held-independence, knowledge-survival, swarm-stop, kdds-queue, swarm-leave, perm-stage, dmn-netstall, sfs-versions |
| **○ OPEN** (design doc, no cert = broken rung) | **14** | memory-thought, web-os, self-access, self-access-design, gpu-compute, gpu-3-wiring, webd-user-space, living-body-inspector, n1-lan-direct-plan, mind-gen0-b, android-always-on, ark-entry, ark-handover, ark-moment-card |
| **N/A** (survey / rationale / CONOPS) | **4** | r3-model-widening (rationale), base-model-survey, moe-distillation-survey, conversation — (survival-network counted separately as L0 CONOPS, outside this table) |
| **DECLINED** (design kept as historical stratum, not a rung to close) | **1** | survival-recip (mk_pino chose pure altruism 2026-07-04) |

**Reading of the finding:** the *shipped organs* are almost all closed rungs; the
open/partial rungs cluster in exactly two frontiers — **embodiment/observation**
(self-access, living-body-inspector, webd, gpu-compute/gpu-3-wiring) and **new
transport/scale** (n1-lan-direct, federation F1–F3, lookup L2/L3, p2p NAT), plus the
two freshly-documented PARTIAL rungs above. These are the honest broken V-rungs.
gap-ledger's OPEN table is 0 because those rows are all CI-enforced *shipped* work;
the OPEN/PARTIAL rungs here are **design-ahead-of-cert** (or, for DMOE-A/Windows,
were briefly **cert-ahead-of-design** until this pass gave them a doc) — a
different and complementary kind of gap — surfaced by the V for the first time.

---

## OUTSIDE THE V — the three-fold reality

The classic V is one pass (design down, verify up). p-kernel actually runs the V
in **three nested ways**:

1. **Per-wave V (the sprint).** Each development wave IS one V traversal: a design
   slice on the left, a cert on the right, joined by a rung, merged only when the
   rung is green. The "implementer ≠ auditor ≠ commander" discipline is the V's
   left-arm/right-arm separation made organizational.

2. **Spiral across waves (the 年輪 / archive).** Stacking many per-wave Vs over time
   is a spiral. `docs/architecture/archive/` is the frozen record of the earlier
   turns — the `philosophy-gap-audit-{,-2..-8}` pile, superseded plans, not-taken
   surveys. Re-filing them would erase the growth rings; the archive is the
   project's memory of its own earlier Vs. It is never re-levelled.

3. **Evolution — the runtime self-V (`50-evolution/`).** Uniquely, this system can
   run the V **on itself while alive**: it self-compiles code (`self-compile.md`),
   admits self-built units through an immune boundary (`selfc-ring3.md`), and runs
   its own mind's math in a crash-isolated ring3 core (`ring3-core.md`). Here the
   "design" and the "verification" are both performed by the running node — the
   left arm and right arm fold inward. This is why `50-evolution/` sits **outside**
   the classic single-pass V: it is a V whose subject is the V-runner itself.

> 迷ったら [survival-network.md](00-concept/survival-network.md)（なぜ）へ戻り、
> どの rung が緑かは [gap-ledger.md](gap-ledger.md) と CI を正本とせよ。
