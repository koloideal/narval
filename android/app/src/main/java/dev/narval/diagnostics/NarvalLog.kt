package dev.narval.diagnostics

import android.content.Context
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/** Shell diagnostics: every line goes to logcat (for adb-driven debugging)
 *  and to a bounded on-device log file the user can export from settings.
 *  Writes happen on a single background executor — logging must never stall
 *  the render loop or the ui thread, and a full/readonly filesystem degrades
 *  to logcat-only silently. */
object NarvalLog {
    private const val LOGCAT_TAG = "narval"
    private const val MAX_FILE_BYTES = 512 * 1024
    private const val TRIM_TO_BYTES = 384 * 1024

    private var logFile: File? = null
    private var writer: ExecutorService? = null
    // SimpleDateFormat is not thread-safe and write() runs on arbitrary
    // caller threads (UI, io coroutines, nfc binder callbacks).
    private val stamp = object : ThreadLocal<SimpleDateFormat>() {
        override fun initialValue() = SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.US)
    }

    @Volatile
    private var ready = false

    fun init(context: Context) {
        if (ready) return
        synchronized(this) {
            if (ready) return
            try {
                val dir = File(context.filesDir, "logs")
                dir.mkdirs()
                logFile = File(dir, "narval.log")
                writer = Executors.newSingleThreadExecutor { runnable ->
                    Thread(runnable, "narval-log").apply { isDaemon = true }
                }
                ready = true
                i("log", "=== session start, narval logging ready ===")
            } catch (_: Exception) {
                // No filesystem, no file log — logcat still works.
            }
        }
    }

    fun i(tag: String, message: String) = write(Log.INFO, tag, message, null)
    fun w(tag: String, message: String) = write(Log.WARN, tag, message, null)
    fun e(tag: String, message: String, error: Throwable? = null) = write(Log.ERROR, tag, message, error)

    /** dump state/inventory info at startup for field diagnosis. */
    fun device(context: Context) {
        val pm = context.packageManager
        i(
            "device",
            "sdk=${android.os.Build.VERSION.SDK_INT} " +
                "nfc=${pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_NFC)} " +
                "ir=${pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_CONSUMER_IR)} " +
                "bt=${pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_BLUETOOTH)}",
        )
    }

    private fun write(level: Int, tag: String, message: String, error: Throwable?) {
        val line = buildString {
            append(stamp.get()!!.format(Date()))
            append(' ')
            append(
                when (level) {
                    Log.INFO -> 'I'
                    Log.WARN -> 'W'
                    else -> 'E'
                },
            )
            append('/')
            append(tag)
            append(": ")
            append(message)
            if (error != null) {
                append(" — ")
                append(error.javaClass.simpleName)
                append(": ")
                append(error.message)
            }
        }
        when (level) {
            Log.INFO -> Log.i(LOGCAT_TAG, "[$tag] $message")
            Log.WARN -> Log.w(LOGCAT_TAG, "[$tag] $message")
            else -> Log.e(LOGCAT_TAG, "[$tag] $message")
        }
        if (!ready) return
        val file = logFile ?: return
        writer?.execute {
            try {
                if (file.length() > MAX_FILE_BYTES) trim(file)
                file.appendText(line + "\n")
            } catch (_: Exception) {
                // Disk pressure or io flakiness must never kill the caller.
            }
        }
    }

    /** Drops the oldest half of the file, keeping whole lines. */
    private fun trim(file: File) {
        try {
            val bytes = file.readBytes()
            val keepFrom = bytes.size - TRIM_TO_BYTES
            var start = keepFrom
            while (start < bytes.size && bytes[start] != '\n'.code.toByte()) start++
            file.writeBytes(bytes.copyOfRange((start + 1).coerceAtMost(bytes.size), bytes.size))
        } catch (_: Exception) {
        }
    }

    /** Full log text for export; capped reads stay off the ui thread by the
     *  caller's discipline (settings actions run in coroutines). */
    fun readAll(): String {
        val file = logFile ?: return ""
        return try {
            if (file.exists()) file.readText() else ""
        } catch (_: Exception) {
            ""
        }
    }

    fun clear() {
        val file = logFile ?: return
        writer?.execute {
            try {
                file.writeText("")
            } catch (_: Exception) {
            }
        }
    }
}
