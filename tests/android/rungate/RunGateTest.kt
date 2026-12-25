/*
 * RunGateTest.kt — JVM unit test for android/.../RunGate.kt (the run-gate
 * decision of PKernelService). Run by tests/android/run_gate_unit.sh.
 *
 * The bug this pins (CI emulator smoke, run 44774377700): the owner taps 灯す
 * below the battery floor -> onStartCommand pierces the gate and boots ->
 * ACTION_BATTERY_CHANGED is STICKY, so the freshly registered receiver fires
 * at once -> reconcile(allowed=false, running=true) -> stopSelf() ~100 ms
 * after the boot. The pierce must survive the gate ticks until the gate
 * opens once; after that the floor pauses the node again as before.
 */

package io.pkernel

import kotlin.system.exitProcess

private var fails = 0
private var passes = 0

private fun check(name: String, ok: Boolean, detail: String) {
    if (ok) { passes++; println("PASS $name") }
    else    { fails++;  println("FAIL $name — $detail") }
}

fun main() {
    val B = RunGate.Action.BOOT
    val S = RunGate.Action.STOP
    val N = RunGate.Action.NONE

    // G1: the smoke bug. Explicit tap below the floor boots, and the sticky
    // battery tick right after must NOT stop the pierced node.
    RunGate().let { g ->
        val boot = g.onStart(allowed = false, userExplicit = true)
        val a = g.reconcile(allowed = false, running = true)
        check("G1-pierce-survives-sticky-tick", boot && a == N, "boot=$boot tick=$a (want true, NONE)")
    }
    // G2: many closed-gate ticks (battery level drifting down) keep the pierce.
    RunGate().let { g ->
        g.onStart(false, true)
        val acts = (1..5).map { g.reconcile(false, true) }
        check("G2-pierce-survives-many-ticks", acts.all { it == N }, "ticks=$acts")
    }
    // G3: background/auto start (BootReceiver, ResumeJobService, sticky restart)
    // with a closed gate never boots and never pierces.
    RunGate().let { g ->
        val boot = g.onStart(allowed = false, userExplicit = false)
        val a = g.reconcile(false, false)
        check("G3-background-start-holds", !boot && a == N, "boot=$boot tick=$a (want false, NONE)")
    }
    // G4: normal floor pause is unchanged: started with the gate open, the gate
    // closes -> STOP.
    RunGate().let { g ->
        val boot = g.onStart(allowed = true, userExplicit = false)
        val a = g.reconcile(false, true)
        check("G4-floor-pauses-unpierced", boot && a == S, "boot=$boot tick=$a (want true, STOP)")
    }
    // G5: the pierce ends once the gate opens (plugged in / above the floor);
    // the next floor crossing pauses as usual.
    RunGate().let { g ->
        g.onStart(false, true)
        val a1 = g.reconcile(true, true)
        val a2 = g.reconcile(false, true)
        check("G5-pierce-ends-when-gate-opens", a1 == N && a2 == S, "open=$a1 close=$a2 (want NONE, STOP)")
    }
    // G6: an explicit tap while the gate is ALREADY open is not a pierce.
    RunGate().let { g ->
        g.onStart(allowed = true, userExplicit = true)
        val a = g.reconcile(false, true)
        check("G6-explicit-tap-on-open-gate-no-pierce", a == S, "tick=$a (want STOP)")
    }
    // G7: resume — gate opens while the service waits unbooted -> BOOT.
    RunGate().let { g ->
        g.onStart(false, false)
        val a = g.reconcile(true, false)
        check("G7-resume-boots", a == B, "tick=$a (want BOOT)")
    }

    // G8 (audit-202): a later start that finds the gate OPEN spends the pierce
    // too (not only a reconcile tick); the next floor crossing pauses.
    RunGate().let { g ->
        g.onStart(false, true)
        val boot = g.onStart(allowed = true, userExplicit = false)
        val a = g.reconcile(false, true)
        check("G8-open-start-ends-pierce", boot && a == S, "boot=$boot close=$a (want true, STOP)")
    }
    // G9 (audit-202): a pierce never boots from a closed-gate tick by itself
    // (booting is onStart's job; a tick with the gate closed only holds).
    RunGate().let { g ->
        g.onStart(false, true)
        val a = g.reconcile(false, false)
        check("G9-closed-tick-never-boots", a == N, "tick=$a (want NONE)")
    }

    // B1 (research/b5-android-gate.md A2): the B5 round gate opens only when
    // charging on unmetered Wi-Fi; 8 cases, exactly one open.
    run {
        var open = 0
        var right = true
        for (ch in listOf(true, false)) for (n in B5Gate.Net.values()) {
            val a = B5Gate.allowed(ch, n)
            if (a) open++
            if (a != (ch && n == B5Gate.Net.UNMETERED_WIFI)) right = false
        }
        check("B1-b5-gate-only-charging-unmetered", open == 1 && right, "open=$open right=$right (want 1, true)")
    }
    // B2: an unknown network closes the B5 gate even while charging
    check("B2-b5-gate-unknown-closed", !B5Gate.allowed(true, B5Gate.Net.UNKNOWN), "unknown+charging opened")

    // K1 (inbox #64-3): the phone is kept awake only while charging, with the
    // owner's consent, and only for a lit star; 8 cases, exactly one holds.
    run {
        var held = 0
        for (ch in listOf(true, false)) for (co in listOf(true, false)) for (r in listOf(true, false))
            if (AwakeGate.hold(ch, co, r)) held++
        check("K1-awake-only-charging-with-consent", held == 1 && AwakeGate.hold(true, true, true), "held=$held (want 1)")
    }
    // K2: opening the app lights the star only with consent
    check("K2-open-lights-only-with-consent", AwakeGate.lightOnOpen(true) && !AwakeGate.lightOnOpen(false), "opened without consent")
    // K3: what the waiting screen says. Nobody asked for the star: asleep, with
    // the button, whatever the battery is (no "plug in", nothing waits for it).
    run {
        val W = AwakeGate.Waiting.values().size
        fun w(asked: Boolean, slept: Boolean, low: Boolean, wifi: Boolean) = AwakeGate.waiting(asked, slept, low, wifi)
        val none = listOf(true, false).all { l -> listOf(true, false).all { f -> w(false, false, l, f) == AwakeGate.Waiting.ASLEEP } }
        val rest = w(true, false, true, true) == AwakeGate.Waiting.CHARGE && w(true, false, false, true) == AwakeGate.Waiting.WIFI &&
                   w(true, true, false, false) == AwakeGate.Waiting.ASLEEP && w(true, false, false, false) == AwakeGate.Waiting.LIGHTING
        check("K3-waiting-screen-tells-why", W == 4 && none && rest, "unasked=$none asked=$rest")
    }

    // R1: "Save & relight" on a running node. Any changed value needs a restart;
    // the same values, or no kernel yet, do not.
    run {
        val p = BootParams(5, "relay", 7400, "k", false)
        val changed = listOf(p.copy(nodeId = 9), p.copy(relayHost = "new"), p.copy(relayPort = 1),
                             p.copy(relayKey = "k2"), p.copy(lanOn = true))
        val all = changed.all { BootParams.restartNeeded(p, it) }
        val none = !BootParams.restartNeeded(p, p.copy()) && !BootParams.restartNeeded(null, p)
        check("R1-new-settings-restart-the-node", all && none, "changed=$all same=$none")
    }
    // R2: only ids the cluster has a row for
    check("R2-node-id-range", listOf(-3, 0, 1, 63, 64, 300).filter { BootParams.nodeIdOk(it) } == listOf(1, 63),
          "accepted ids outside 1..63")

    // L1: nobody reads the log for a long time -> what waits stays capped, newest kept
    LogRing(100).let { r ->
        for (i in 1..1000) r.append("line $i\n")
        val d = r.drain()
        check("L1-unread-log-capped", d.length == 100 && d.endsWith("line 1000\n") && r.drain() == "", "len=${d.length}")
    }
    // L2: the page seeds itself with the snapshot, then tails: no text twice
    LogRing(100).let { r ->
        r.append("old ")
        val s = r.snapshot()
        r.append("new")
        val d = r.drain()
        check("L2-snapshot-then-tail-once", s == "old " && d == "new", "snapshot='$s' drain='$d'")
    }
    // L3: a character cut between two reads comes out whole, at every cut
    run {
        val b = "a灯す😀z".toByteArray()
        val ok = (0..b.size).all { cut ->
            val u = Utf8Stream()
            u.decode(b, cut) + u.decode(b.copyOfRange(cut, b.size), b.size - cut) == "a灯す😀z"
        }
        check("L3-utf8-cut-between-reads", ok, "a cut character was replaced")
    }

    println("[rungate] $passes passed, $fails failed")
    exitProcess(if (fails == 0) 0 else 1)
}
