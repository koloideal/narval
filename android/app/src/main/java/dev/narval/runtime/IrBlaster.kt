package dev.narval.runtime

import android.content.Context
import android.hardware.ConsumerIrManager
import android.util.Log

/**
 * Bridges completed guest infrared transmissions into the phone's real ir
 * blaster. The flipper edge stream and the android pattern share the same
 * shape — alternating mark/space durations in microseconds under one
 * carrier — so the bridge is a marshalling exercise, not emulation.
 * Phones without a blaster degrade to a correct empty backend: nothing
 * transmits, nothing crashes.
 */
class IrBlaster(context: Context) {
    private val ir: ConsumerIrManager? =
        context.getSystemService(Context.CONSUMER_IR_SERVICE) as? ConsumerIrManager

    val available: Boolean = ir?.hasIrEmitter() == true

    /**
     * @param packed [frequency, startFromMark, duration0, duration1, ...]
     */
    fun transmit(packed: LongArray) {
        val blaster = ir ?: return
        if(!blaster.hasIrEmitter()) return
        if(packed.size < 3) return

        val frequency = packed[0].toInt()
        val startFromMark = packed[1] != 0L
        val durations = packed.copyOfRange(2, packed.size)

        // ConsumerIrManager requires the pattern to start with a mark. A
        // space-first stream gets a minimal leading mark — one carrier cycle
        // is physically invisible to receivers but keeps the alternation
        // phase honest for everything after it.
        val pattern: IntArray = if(startFromMark) {
            IntArray(durations.size) { durations[it].toInt() }
        } else {
            val leadingMarkUs = (1_000_000L / frequency.coerceAtLeast(1)).toInt().coerceAtLeast(1)
            IntArray(durations.size + 1) { if(it == 0) leadingMarkUs else durations[it - 1].toInt() }
        }

        // android validates the total length and individual durations; a
        // malformed or adversarial stream is dropped rather than crashing
        // the runtime thread.
        if(pattern.any { it <= 0 }) return
        try {
            blaster.transmit(frequency, pattern)
            dev.narval.diagnostics.NarvalLog.i(
                "ir",
                "transmitted ${pattern.size} durations @ ${frequency}Hz",
            )
        } catch(e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ir", "transmit rejected", e)
        }
    }
}
