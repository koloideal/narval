package dev.narval.runtime

/**
 * JNI bridge to the Narval HLE runtime. All native calls are synchronized
 * inside the bridge; the runtime executes on its own native thread once
 * started.
 */
class NarvalRuntime {
    private var handle: Long = nativeCreate()

    val isValid: Boolean get() = handle != 0L

    fun loadFap(bytes: ByteArray): String? = nativeLoadFap(handle, bytes)

    fun start(): Boolean = nativeStart(handle)

    fun stop() = nativeStop(handle)

    fun destroy() {
        if (handle != 0L) {
            nativeDestroy(handle)
            handle = 0
        }
    }

    /** Returns 128x64 pixels, 1 for set (black) and 0 for clear. */
    fun framebuffer(): IntArray? = nativeFramebuffer(handle)

    fun injectInput(key: InputKey, type: InputType) =
        nativeInjectInput(handle, key.ordinal, type.ordinal)

    fun isFinished(): Boolean = nativeIsFinished(handle)

    enum class InputKey { Up, Down, Right, Left, Ok, Back }
    enum class InputType { Press, Release, Short, Long, Repeat }

    companion object {
        init {
            System.loadLibrary("narval_jni")
        }
    }
}

private external fun nativeCreate(): Long
private external fun nativeLoadFap(handle: Long, bytes: ByteArray): String?
private external fun nativeStart(handle: Long): Boolean
private external fun nativeStop(handle: Long)
private external fun nativeDestroy(handle: Long)
private external fun nativeFramebuffer(handle: Long): IntArray?
private external fun nativeInjectInput(handle: Long, key: Int, type: Int)
private external fun nativeIsFinished(handle: Long): Boolean
