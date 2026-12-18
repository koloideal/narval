package dev.narval.runtime

import android.content.Context
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Build
import android.os.VibrationEffect as AndroidVibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.cancel
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/**
 * Executes guest notification effects on real phone hardware: vibration
 * pulses go to the vibrator as a waveform, notes are synthesized as piezo-like
 * square-ish sine bleeps through an AudioTrack. Honors the user's settings —
 * a disabled channel is dropped before scheduling.
 */
class EffectPlayer(
    context: Context,
    private val vibrationEnabled: () -> Boolean,
    private val soundEnabled: () -> Boolean,
) {
    private val vibrator: Vibrator? = if (Build.VERSION.SDK_INT >= 31) {
        (context.getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as? VibratorManager)?.defaultVibrator
    } else {
        @Suppress("DEPRECATION")
        context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
    }

    private val scope = CoroutineScope(Dispatchers.Default)

    /** Cancels every scheduled tone/vibration job. The screen owning this
     *  player must call it on dispose — otherwise the scope outlives the
     *  composition and keeps dispatching after exit. */
    fun close() {
        scope.cancel()
    }

    fun play(effect: NotificationEffect) {
        if (vibrationEnabled() && effect.pulses.isNotEmpty()) {
            playVibration(effect.pulses)
        }
        if (soundEnabled() && effect.notes.isNotEmpty()) {
            playNotes(effect.notes)
        }
    }

    /** Single shell-side buzz for ui affordances (exit confirmation), distinct
     *  from guest effects but honoring the same vibration setting. */
    fun buzz(durationMs: Long) {
        if (!vibrationEnabled()) return
        val vib = vibrator ?: return
        if (!vib.hasVibrator()) return
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                vib.vibrate(AndroidVibrationEffect.createOneShot(durationMs, AndroidVibrationEffect.DEFAULT_AMPLITUDE))
            } else {
                @Suppress("DEPRECATION")
                vib.vibrate(durationMs)
            }
        } catch (_: Exception) {
            // Haptics are feedback, never worth a crash.
        }
    }

    private fun playVibration(pulses: List<NotificationEffect.Pulse>) {
        val vib = vibrator ?: return
        if (!vib.hasVibrator()) return
        // Waveform: alternating off/on segments starting with the first delay.
        val total = pulses.maxOf { it.startMs + it.durationMs }
        if (total <= 0 || total > 10000) return
        val segments = ArrayList<Long>()
        var cursor = 0L
        for (pulse in pulses.sortedBy { it.startMs }) {
            if (pulse.startMs > cursor) {
                segments += pulse.startMs - cursor
                cursor = pulse.startMs
            }
            val end = cursor + pulse.durationMs
            segments += pulse.durationMs
            cursor = end
        }
        if (segments.isEmpty()) return
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                vib.vibrate(AndroidVibrationEffect.createWaveform(segments.toLongArray(), -1))
            } else {
                @Suppress("DEPRECATION")
                vib.vibrate(segments.sum())
            }
        } catch (_: Exception) {
            // Haptics are feedback, never worth a crash.
        }
    }

    private fun playNotes(notes: List<NotificationEffect.Note>) {
        val ordered = notes.sortedBy { it.startMs }
        scope.launch {
            var cursor = 0L
            for (note in ordered) {
                val gap = note.startMs - cursor
                if (gap > 0) delay(gap)
                tone(note.frequency, note.durationMs.toInt(), note.volume)
                cursor = note.startMs + note.durationMs
            }
        }
    }

    /** Short piezo-flavored bleep: sine with a fast decay envelope. */
    private fun tone(frequency: Float, durationMs: Int, volume: Float) {
        if (frequency <= 0f || durationMs <= 0) return
        val sampleRate = 22050
        val count = sampleRate * durationMs.coerceAtMost(2000) / 1000
        val samples = ShortArray(count)
        val amplitude = (volume.coerceIn(0f, 1f) * 9000f).coerceAtLeast(1500f)
        for (i in 0 until count) {
            val t = i.toDouble() / sampleRate
            val envelope = 1.0 - 0.6 * i / count
            samples[i] = (kotlin.math.sin(2.0 * Math.PI * frequency * t) * amplitude * envelope).toInt().toShort()
        }
        try {
            val track = AudioTrack.Builder()
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setSampleRate(sampleRate)
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                        .build(),
                )
                .setBufferSizeInBytes(count * 2)
                .setTransferMode(AudioTrack.MODE_STATIC)
                .build()
            track.write(samples, 0, count)
            track.play()
            scope.launch {
                delay(durationMs + 60L)
                runCatching {
                    track.stop()
                    track.release()
                }
            }
        } catch (_: Exception) {
            // Audio is best-effort feedback; a busy or missing output never
            // breaks the emulated application.
        }
    }
}
