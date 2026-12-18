package dev.narval.runtime

/**
 * JNI bridge to the Narval HLE runtime. All native calls are synchronized
 * inside the bridge; the runtime executes on its own native thread once
 * started.
 */
class NarvalRuntime(storagePath: String) {
    private var handle: Long = nativeCreate(storagePath)

    val isValid: Boolean get() = handle != 0L

    fun loadFap(bytes: ByteArray, appid: String): String? = nativeLoadFap(handle, bytes, appid)

    fun start(): Boolean = nativeStart(handle)

    fun stop() = nativeStop(handle)

    /** Freezes the pump loop without tearing the runtime down: virtual time
     *  stops advancing, so the guest resumes exactly where it was. Used when
     *  the activity goes to the background. */
    fun setPaused(paused: Boolean) = nativeSetPaused(handle, paused)

    fun destroy() {
        if (handle != 0L) {
            nativeDestroy(handle)
            handle = 0
        }
    }

    /**
     * Expands the current frame into [target] as argb8888 with [pixelColor]
     * for set pixels (transparent elsewhere), but only when the content
     * changed since the previous call. [target] must be a direct byte buffer
     * of at least 128*64*4 bytes. Returns true when fresh pixels were
     * written; false means the previous frame still stands and the caller
     * can skip re-uploading anything. An unchanged poll costs one lock and
     * a 1kb memcmp — cheap enough to run at vsync cadence.
     */
    fun frameIntoDirect(target: java.nio.ByteBuffer, pixelColor: Int): Boolean =
        nativeFrameIntoDirect(handle, target, pixelColor) == 1

    fun injectInput(key: InputKey, type: InputType) =
        nativeInjectInput(handle, key.ordinal, type.ordinal)

    fun isFinished(): Boolean = nativeIsFinished(handle)

    /** Non-null when the pump thread died on a guest fault — the app crashed
     *  rather than exiting cleanly. */
    fun runtimeError(): String? = nativeRuntimeError(handle)

    /**
     * Drains one completed infrared transmission, or null. Packed as
     * [frequency, startFromMark, duration0, duration1, ...] microseconds.
     */
    fun pollIr(): LongArray? = nativePollIr(handle)

    /**
     * Registers the object whose transceive(ByteArray) method forwards
     * frames to the real card in the field, or clears it with null.
     */
    fun registerNfcBridge(bridge: Any?) = nativeRegisterNfcBridge(handle, bridge)

    /**
     * Registers the ble peripheral object implementing the flipper serial
     * gatt profile against the real radio, or clears it with null. The
     * object must expose startAdvertising/stopAdvertising/sendIndication/
     * updateFlowCredit/setRpcActive/disconnect — see BlePeripheral.
     */
    fun registerBleBridge(bridge: Any?) = nativeRegisterBleBridge(handle, bridge)

    // Ble injection entry points, called from gatt binder callbacks by the
    // registered BlePeripheral. Each one records field state host-side only;
    // guest-visible effects materialize on the runtime thread in the pump.

    fun bleConnected(mtu: Int) = nativeBleConnected(handle, mtu)

    fun bleDisconnected() = nativeBleDisconnected(handle)

    fun bleMtuChanged(mtu: Int) = nativeBleMtuChanged(handle, mtu)

    fun bleRx(bytes: ByteArray) = nativeBleRx(handle, bytes)

    fun bleTxConfirmed() = nativeBleTxConfirmed(handle)

    fun bleRpcReset() = nativeBleRpcReset(handle)

    /**
     * Notifies the runtime that a real nfc tag entered the phone's field.
     * Protocol ids use the flipper enum ordering (iso14443-3a = 0).
     */
    fun injectNfcTag(
        protocols: IntArray,
        uid: ByteArray,
        atqa: Int,
        sak: Int,
        memory: ByteArray = byteArrayOf(),
        version: ByteArray = byteArrayOf(),
        signature: ByteArray = byteArrayOf(),
        historicalBytes: ByteArray = byteArrayOf(),
    ) = nativeInjectNfcTag(handle, protocols, uid, atqa, sak, memory, version, signature, historicalBytes)

    /**
     * Drains one pending notification effect from the guest, or null.
     * The native array packs [vibroCount, noteCount, (vibroStart, vibroDuration)*,
     * (noteFrequency, noteVolume, noteStart, noteDuration)*] — timings in ms.
     */
    fun pollEffect(): NotificationEffect? {
        val packed = nativePollEffect(handle) ?: return null
        if (packed.size < 2) return null
        val vibroCount = packed[0].toInt()
        val noteCount = packed[1].toInt()
        val pulses = ArrayList<NotificationEffect.Pulse>(vibroCount)
        val notes = ArrayList<NotificationEffect.Note>(noteCount)
        var at = 2
        repeat(vibroCount) {
            if (at + 1 >= packed.size) return null
            pulses += NotificationEffect.Pulse(packed[at].toLong(), packed[at + 1].toLong())
            at += 2
        }
        repeat(noteCount) {
            if (at + 3 >= packed.size) return null
            notes += NotificationEffect.Note(packed[at], packed[at + 1], packed[at + 2].toLong(), packed[at + 3].toLong())
            at += 4
        }
        return NotificationEffect(pulses, notes)
    }

    /** Current status led color as 0xRRGGBB; 0 means the led is dark. */
    fun ledColor(): Int = nativeLedColor(handle)

    enum class InputKey { Up, Down, Right, Left, Ok, Back }
    enum class InputType { Press, Release, Short, Long, Repeat }

    companion object {
        init {
            System.loadLibrary("narval_jni")
        }
    }
}

private external fun nativeCreate(storagePath: String): Long
private external fun nativeLoadFap(handle: Long, bytes: ByteArray, appid: String): String?
private external fun nativeStart(handle: Long): Boolean
private external fun nativeStop(handle: Long)
private external fun nativeSetPaused(handle: Long, paused: Boolean)
private external fun nativeDestroy(handle: Long)
private external fun nativeFrameIntoDirect(handle: Long, target: java.nio.ByteBuffer, pixelColor: Int): Int
private external fun nativeInjectInput(handle: Long, key: Int, type: Int)
private external fun nativeIsFinished(handle: Long): Boolean
private external fun nativeRuntimeError(handle: Long): String?
private external fun nativePollEffect(handle: Long): FloatArray?
private external fun nativeLedColor(handle: Long): Int
private external fun nativePollIr(handle: Long): LongArray?
private external fun nativeRegisterNfcBridge(handle: Long, bridge: Any?)
private external fun nativeRegisterBleBridge(handle: Long, bridge: Any?)
private external fun nativeBleConnected(handle: Long, mtu: Int)
private external fun nativeBleDisconnected(handle: Long)
private external fun nativeBleMtuChanged(handle: Long, mtu: Int)
private external fun nativeBleRx(handle: Long, bytes: ByteArray)
private external fun nativeBleTxConfirmed(handle: Long)
private external fun nativeBleRpcReset(handle: Long)
private external fun nativeInjectNfcTag(
        handle: Long,
        protocols: IntArray,
        uid: ByteArray,
        atqa: Int,
        sak: Int,
        memory: ByteArray,
        version: ByteArray,
        signature: ByteArray,
        historicalBytes: ByteArray,
    )

/** Vibration/sound effect timeline decoded from a guest notification sequence. */
data class NotificationEffect(
    val pulses: List<Pulse>,
    val notes: List<Note>,
) {
    data class Pulse(val startMs: Long, val durationMs: Long)
    data class Note(val frequency: Float, val volume: Float, val startMs: Long, val durationMs: Long)
}
