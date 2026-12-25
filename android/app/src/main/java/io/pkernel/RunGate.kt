/*
 * RunGate.kt — the pure battery/WiFi run-gate decision of PKernelService.
 *
 * Split out of PKernelService so the decision can be unit-tested on a plain
 * JVM (no Android imports here): tests/android/run_gate_unit.sh compiles this
 * file together with tests/android/rungate/RunGateTest.kt.
 *
 * The service asks two questions:
 *   onStart(allowed, userExplicit)  — onStartCommand: boot the kernel now?
 *   reconcile(allowed, running)     — each battery/network tick: boot, stop
 *                                     (stopSelf), or leave it alone?
 * `allowed` is PKernelService.runAllowed() (battery floor AND WiFi-only).
 *
 * The PIERCE: when the owner taps 灯す while the gate is closed, the star
 * lights anyway (EXTRA_USER_EXPLICIT). Before this class the service did not
 * REMEMBER that: ACTION_BATTERY_CHANGED is sticky, so the receiver registered
 * in onStartCommand fired at once, saw "closed gate + running" and stopSelf()ed
 * ~100 ms after the boot (CI emulator smoke, run 44774377700). Now the pierce
 * holds until the gate opens once (plugged in / above the floor / back on
 * WiFi); from then on a closing gate pauses the node as before. Background
 * starts (BootReceiver, ResumeJobService, sticky restart) never pierce.
 */

package io.pkernel

import java.util.concurrent.atomic.AtomicBoolean

/** What a node is booted with. */
data class BootParams(val nodeId: Int, val relayHost: String, val relayPort: Int,
                      val relayKey: String, val lanOn: Boolean) {
    companion object {
        /** Ids the cluster has a row for: 1..DNODE_MAX-1 (drpc.h). */
        const val NODE_ID_MAX = 63
        fun nodeIdOk(id: Int): Boolean = id in 1..NODE_ID_MAX

        /** A kernel already runs with `live` (null: none) and a start asks for
         *  `want`: only a new process can take the new values. */
        fun restartNeeded(live: BootParams?, want: BootParams): Boolean =
            live != null && live != want   // NC-RESTART
    }
}

class RunGate {
    enum class Action { BOOT, STOP, NONE }

    // Ticks come from the main looper (battery receiver) AND the
    // ConnectivityManager callback thread, so the flag is atomic.
    private val pierced = AtomicBoolean(false)

    /** True while an owner's tap is holding the star lit through a closed gate. */
    val isPierced: Boolean get() = pierced.get()

    /** onStartCommand: should this start boot the kernel? */
    fun onStart(allowed: Boolean, userExplicit: Boolean): Boolean {
        if (allowed) {
            pierced.set(false)
            return true
        }
        if (userExplicit) {   // NC-EXPLICIT-ONLY
            pierced.set(true)
            return true
        }
        return false
    }

    /** One reconcile tick (battery receiver / network callback). */
    fun reconcile(allowed: Boolean, running: Boolean): Action {
        if (allowed) {
            pierced.set(false)   // NC-CLEAR-PIERCE: the gate opened once, the pierce is spent
            return if (running) Action.NONE else Action.BOOT
        }
        if (!running) return Action.NONE
        if (pierced.get()) return Action.NONE   // NC-KEEP-PIERCE
        return Action.STOP
    }
}

/*
 * AwakeGate — the owner's consent "keep my star awake" (inbox #64-3, 2026-12-25;
 * PKernelService.PREF_KEEP_AWAKE, default off). It is asked in two places:
 *   hold         the CPU is kept awake (a partial wake lock) only for a lit star,
 *                while the phone charges. On battery the phone may sleep, and the
 *                star is quiet until it wakes.
 *   lightOnOpen  opening the app lights the star. Without consent it only shows
 *                the sky with the 灯す button; a tap on that lights it as before.
 * `waiting` is what the galaxy's waiting screen says while no star answers.
 */
object AwakeGate {
    enum class Waiting { CHARGE, WIFI, ASLEEP, LIGHTING }

    fun hold(charging: Boolean, consent: Boolean, running: Boolean): Boolean =
        charging && consent && running   // NC-AWAKE

    fun lightOnOpen(consent: Boolean): Boolean = consent   // NC-OPEN

    /** asked: the service runs, or a start was asked for from this screen. If not,
     *  nothing waits for the charger or for Wi-Fi: only a tap lights the star. */
    fun waiting(asked: Boolean, sleptByChoice: Boolean, batteryLow: Boolean, noWifi: Boolean): Waiting {
        if (!asked) return Waiting.ASLEEP   // NC-UNASKED
        if (batteryLow) return Waiting.CHARGE
        if (noWifi) return Waiting.WIFI
        return if (sleptByChoice) Waiting.ASLEEP else Waiting.LIGHTING
    }
}

/*
 * B5Gate — when the B5 round may run on a phone (research/b5-android-gate.md
 * §2 3): only while charging AND on unmetered Wi-Fi. Unlike the run-gate,
 * an unknown network state CLOSES it (a round costs data; the run-gate
 * fails open so a node is not paused by a transient). PKernelService sends
 * the answer to the kernel (PKernel.nativeSetB5Allowed) on every tick.
 */
object B5Gate {
    enum class Net { UNMETERED_WIFI, METERED, NONE, UNKNOWN }

    fun allowed(charging: Boolean, net: Net): Boolean {
        if (!charging) return false              // NC-B5-CHARGING
        if (net == Net.UNKNOWN) return false     // NC-B5-UNKNOWN-CLOSED
        return net == Net.UNMETERED_WIFI
    }
}
