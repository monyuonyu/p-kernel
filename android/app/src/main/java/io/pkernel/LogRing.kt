/*
 * LogRing.kt — the kernel's text output, kept for the engineer page.
 *
 * No Android imports, so tests/android/run_gate_unit.sh tests it on a plain
 * JVM together with RunGate.kt.
 */

package io.pkernel

import java.nio.ByteBuffer
import java.nio.CharBuffer
import java.nio.charset.CodingErrorAction
import java.nio.charset.StandardCharsets

/** The newest `cap` characters, and the part of them no reader has taken yet.
 *  Both are capped: a node runs for weeks with the engineer page never opened,
 *  so nothing may wait for a reader. */
class LogRing(private val cap: Int) {
    private val all = StringBuilder()
    private val pending = StringBuilder()

    private fun trim(b: StringBuilder) {
        if (b.length > cap) b.delete(0, b.length - cap)
    }

    @Synchronized
    fun append(s: String) {
        all.append(s)
        trim(all)
        pending.append(s)
        trim(pending)   // NC-LOG-CAP
    }

    /** What was appended since the last drain() or snapshot(). */
    @Synchronized
    fun drain(): String {
        val out = pending.toString()
        pending.setLength(0)
        return out
    }

    /** The whole ring. Its text counts as read: the next drain() starts after it. */
    @Synchronized
    fun snapshot(): String {
        pending.setLength(0)   // NC-LOG-ONCE
        return all.toString()
    }
}

/** UTF-8 read in chunks: a character cut at the end of one chunk is kept for
 *  the next instead of becoming U+FFFD twice. */
class Utf8Stream {
    private val dec = StandardCharsets.UTF_8.newDecoder()
        .onMalformedInput(CodingErrorAction.REPLACE)
        .onUnmappableCharacter(CodingErrorAction.REPLACE)
    private var rest = ByteArray(0)

    fun decode(buf: ByteArray, n: Int): String {
        val src = ByteBuffer.wrap(rest + buf.copyOf(n))
        val out = CharBuffer.allocate(src.remaining() + 1)
        dec.decode(src, out, false)
        rest = ByteArray(src.remaining())
        src.get(rest)
        return String(out.array(), 0, out.position())
    }
}
