package dev.narval.library

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.ByteArrayInputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URI
import java.util.zip.GZIPInputStream

/**
 * Preinstalled firmware system applications — the built-in NFC/Sub-GHz/IR and
 * friends a real Flipper ships on its sd card image. The gpl-licensed .fap
 * binaries are never bundled with the app; they are downloaded once from the
 * official update server as part of the firmware resources bundle and cached
 * in app-private storage, same posture as the catalog client. Everything in
 * here degrades quietly: without network and without a cache the system
 * entries are simply not installable.
 */
object SystemAppsRepository {
    const val VERSION = "1.5.1"
    private const val RESOURCES_URL =
        "https://update.flipperzero.one/builds/firmware/$VERSION/flipper-z-f7-resources-$VERSION.tgz"
    private const val CATEGORY = "system"
    private val SD_DATA_DIRS = listOf("infrared", "nfc", "subghz", "lfrfid", "badusb", "u2f", "ibutton")

    private data class SystemAppEntry(
        val id: String,
        val name: String,
        val description: String,
        val category: String,
    )

    private var manifestCache: List<SystemAppEntry>? = null

    private fun manifest(context: Context): List<SystemAppEntry> {
        manifestCache?.let { return it }
        val parsed = runCatching {
            val json = JSONObject(context.assets.open("system_apps.json").bufferedReader().readText())
            val array = json.getJSONArray("apps")
            (0 until array.length()).map { i ->
                val o = array.getJSONObject(i)
                SystemAppEntry(
                    id = o.getString("id"),
                    name = o.getString("name"),
                    description = o.getString("description"),
                    category = o.optString("category"),
                )
            }
        }.getOrNull().orEmpty()
        if (parsed.isEmpty()) {
            dev.narval.diagnostics.NarvalLog.e("system", "system_apps.json missing or unparsable")
        }
        manifestCache = parsed
        return parsed
    }

    /** The system entries as catalog rows: synthetic uids keep them
     *  namespace-clean against the official catalog, the shared "system"
     *  category is what surfaces the System filter chip. */
    fun systemApps(context: Context): List<CatalogApp> =
        manifest(context).map { entry ->
            CatalogApp(
                uid = "system/${entry.id}",
                alias = entry.id,
                name = entry.name,
                author = "Flipper Devices",
                shortDescription = entry.description,
                versionName = VERSION,
                versionUid = "system/${entry.id}",
                category = CATEGORY,
                sdkTarget = "f7",
                sdkApi = "88.2",
            )
        }

    fun systemAppIds(context: Context): Set<String> =
        manifest(context).map { it.id }.toSet()

    /** Store-page detail synthesized locally — there is no remote catalog
     *  entry behind a synthetic system uid, so the detail screen must not
     *  burn a network roundtrip on a guaranteed 404. */
    fun detailFor(context: Context, app: CatalogApp): CatalogDetail? {
        val entry = manifest(context).firstOrNull { "system/${it.id}" == app.uid } ?: return null
        return CatalogDetail(
            description = entry.description +
                "\n\nBuilt-in system application from the official Flipper Zero firmware " +
                "$VERSION resources (firmware category \"${entry.category}\"). " +
                "The .fap is downloaded once from update.flipperzero.one and cached on the device.",
            changelog = "",
            iconUri = "",
            screenshots = emptyList(),
            downloads = 0,
        )
    }

    private fun resourcesDir(context: Context) = File(context.filesDir, "system_resources")
    private fun appsDir(context: Context) = File(resourcesDir(context), "apps")
    private fun appsDataDir(context: Context) = File(resourcesDir(context), "apps_data")
    private fun markerFile(context: Context) = File(resourcesDir(context), ".extracted-$VERSION")

    private val downloadMutex = Mutex()

    /** Extraction is trusted only when the marker and every single fap made
     *  it — a partial tree must re-download instead of half-working. */
    fun resourcesReady(context: Context): Boolean {
        if (!markerFile(context).exists()) return false
        return manifest(context).all { File(appsDir(context), "${it.id}.fap").exists() }
    }

    /** Suspend until the resources bundle is extracted; false means the
     *  download or the extraction failed and nothing is usable. */
    suspend fun ensureResources(context: Context): Boolean = withContext(Dispatchers.IO) {
        if (resourcesReady(context)) return@withContext true
        downloadMutex.withLock {
            // Re-checked inside the lock: a parallel install may have just
            // finished the one download this device ever needs.
            if (!resourcesReady(context)) {
                downloadAndExtract(context)
            }
        }
        resourcesReady(context)
    }

    /** Forces a fresh download even over a healthy cache — the escape hatch
     *  for a corrupted or outdated extraction. */
    suspend fun refreshResources(context: Context): Boolean = withContext(Dispatchers.IO) {
        downloadMutex.withLock {
            downloadAndExtract(context)
        }
        resourcesReady(context)
    }

    /** Raw bytes of one extracted system fap; null when the resources were
     *  never downloaded or the read fails. */
    suspend fun fapBytes(context: Context, appid: String): ByteArray? = withContext(Dispatchers.IO) {
        val file = File(appsDir(context), "$appid.fap")
        if (!file.exists()) null else runCatching { file.readBytes() }.getOrNull()
    }

    /** Seeds the factory apps_data tree (plugin .fal files and bundled data)
     *  into the virtual storage backing, mirroring what the firmware sd image
     *  ships. Copy-if-missing on purpose: apps_data is user-writable data on
     *  hardware, and overwriting it would destroy user files — re-running
     *  the seed heals deletions without touching what exists. */
    fun seedSystemData(context: Context, storageRoot: File) {
        val source = appsDataDir(context)
        if (!source.isDirectory) return
        val target = File(storageRoot, "ext/apps_data")
        var copied = 0
        for (file in source.walkTopDown()) {
            if (!file.isFile) continue
            val dest = File(target, file.relativeTo(source).path)
            if (dest.exists()) continue
            dest.parentFile?.mkdirs()
            runCatching { file.copyTo(dest, overwrite = false) }
                .onSuccess { copied++ }
        }
        val sdSource = File(resourcesDir(context), "sddata")
        if (sdSource.isDirectory) {
            for (top in sdSource.listFiles().orEmpty()) {
                if (!top.isDirectory) continue
                val sdTarget = File(storageRoot, "ext/${top.name}")
                for (file in top.walkTopDown()) {
                    if (!file.isFile) continue
                    val dest = File(sdTarget, file.relativeTo(top).path)
                    if (dest.exists()) continue
                    dest.parentFile?.mkdirs()
                    runCatching { file.copyTo(dest, overwrite = false) }
                        .onSuccess { copied++ }
                }
            }
        }
        if (copied > 0) {
            dev.narval.diagnostics.NarvalLog.i("system", "seeded $copied apps_data files into vfs")
        }
    }

    /** Drops the downloaded resources; the next system install re-downloads. */
    fun clearCache(context: Context) {
        manifestCache = null
        resourcesDir(context).deleteRecursively()
    }

    private fun downloadAndExtract(context: Context) {
        dev.narval.diagnostics.NarvalLog.i("system", "downloading firmware resources $VERSION")
        val bytes = httpGetBytes(RESOURCES_URL)
        if (bytes == null) {
            dev.narval.diagnostics.NarvalLog.w("system", "resources download failed — offline?")
            return
        }
        // Extract into a sibling directory and swap: a failed or interrupted
        // pass must not destroy a previously healthy tree.
        val temp = File(context.filesDir, "system_resources.new")
        temp.deleteRecursively()
        val extracted = runCatching { extractResources(bytes, temp); true }.getOrElse {
            dev.narval.diagnostics.NarvalLog.w("system", "resources extraction failed: ${it.message}")
            false
        }
        val missing = manifest(context).filter { !File(temp, "apps/${it.id}.fap").exists() }
        if (!extracted || missing.isNotEmpty()) {
            if (extracted) {
                dev.narval.diagnostics.NarvalLog.w(
                    "system",
                    "bundle misses faps: ${missing.joinToString { it.id }}",
                )
            }
            temp.deleteRecursively()
            return
        }
        runCatching { File(temp, ".extracted-$VERSION").writeText("$VERSION\n") }
        val target = resourcesDir(context)
        // Swap through a backup rename: between delete and rename the tree
        // would otherwise be missing entirely, failing concurrent installs.
        val backup = File(context.filesDir, "system_resources.bak")
        backup.deleteRecursively()
        if (target.exists()) target.renameTo(backup)
        if (temp.renameTo(target)) {
            backup.deleteRecursively()
            dev.narval.diagnostics.NarvalLog.i("system", "resources extracted: ${bytes.size} bytes bundle")
        } else {
            dev.narval.diagnostics.NarvalLog.e("system", "cannot move extracted resources into place")
            temp.deleteRecursively()
        }
    }

    /** Streaming pass over the resources tar: keeps only the system app faps
     *  (flattened — the firmware category directory is packaging, not
     *  identity) and the apps_data tree; everything else, including the
     *  multi-megabyte dolphin animation set, never touches the disk. Entry
     *  names are archive-controlled, so dot-dot and absolute paths are
     *  rejected rather than normalized. */
    private fun extractResources(tgz: ByteArray, outDir: File) {
        GZIPInputStream(ByteArrayInputStream(tgz)).use { stream ->
            val header = ByteArray(512)
            while (readFully(stream, header)) {
                if (header.all { it.toInt() == 0 }) break
                val name = tarString(header, 0, 100).removePrefix("./")
                val prefix = tarString(header, 345, 155)
                val fullName = if (prefix.isNotEmpty()) "$prefix/$name" else name
                val size = tarOctal(header, 124, 12)
                val type = header[156]
                val target = targetFor(fullName, outDir)
                if ((type == '0'.code.toByte() || type == 0.toByte()) && target != null) {
                    target.parentFile?.mkdirs()
                    target.outputStream().use { out -> copyN(stream, out, size) }
                } else {
                    skipFully(stream, size)
                }
                val padding = (512 - size % 512) % 512
                if (padding > 0) skipFully(stream, padding)
            }
        }
    }

    private fun targetFor(entryName: String, outDir: File): File? {
        if (entryName.startsWith("/") || entryName.split('/').any { it == ".." }) return null
        if (entryName.startsWith("resources/apps/") && entryName.endsWith(".fap")) {
            return File(outDir, "apps/${entryName.substringAfterLast('/')}")
        }
        if (entryName.startsWith("resources/apps_data/")) {
            val rest = entryName.removePrefix("resources/apps_data/")
            if (rest.isNotEmpty()) return File(outDir, "apps_data/$rest")
        }
        // Sd-root data dirs carry functionally important assets: infrared's
        // universal-remote databases (tv.ir/ac.ir/...), nfc's aid/dict files,
        // badusb keyboard layouts. Without them the apps run but those
        // features see empty data — a wiped-sd-card experience. The multi-MB
        // dolphin animation set stays excluded: nothing in the emulator
        // consumes it.
        for (dir in SD_DATA_DIRS) {
            val prefix = "resources/$dir/"
            if (entryName.startsWith(prefix)) {
                val rest = entryName.removePrefix(prefix)
                if (rest.isNotEmpty()) return File(outDir, "sddata/$dir/$rest")
            }
        }
        return null
    }

    private fun tarString(block: ByteArray, offset: Int, length: Int): String {
        var end = offset
        val limit = offset + length
        while (end < limit && block[end].toInt() != 0) end++
        return String(block, offset, end - offset, Charsets.UTF_8)
    }

    private fun tarOctal(block: ByteArray, offset: Int, length: Int): Long {
        var value = 0L
        var started = false
        for (i in offset until offset + length) {
            val c = block[i].toInt()
            if (c in '0'.code..'7'.code) {
                value = value * 8 + (c - '0'.code)
                started = true
            } else if (started) {
                break
            }
        }
        return value
    }

    private fun readFully(stream: InputStream, buffer: ByteArray): Boolean {
        var offset = 0
        while (offset < buffer.size) {
            val read = stream.read(buffer, offset, buffer.size - offset)
            if (read < 0) return false
            offset += read
        }
        return true
    }

    private fun skipFully(stream: InputStream, count: Long) {
        var remaining = count
        while (remaining > 0) {
            val skipped = stream.skip(remaining)
            if (skipped > 0) {
                remaining -= skipped
            } else if (stream.read() >= 0) {
                remaining--
            } else {
                return
            }
        }
    }

    private fun copyN(stream: InputStream, out: OutputStream, count: Long) {
        val buffer = ByteArray(8192)
        var remaining = count
        while (remaining > 0) {
            val read = stream.read(buffer, 0, minOf(buffer.size.toLong(), remaining).toInt())
            if (read < 0) throw IOException("truncated tar payload")
            out.write(buffer, 0, read)
            remaining -= read
        }
    }

    private fun httpGetBytes(url: String): ByteArray? {
        return try {
            val connection = URI(url).toURL().openConnection() as HttpURLConnection
            connection.connectTimeout = 10000
            connection.readTimeout = 20000
            connection.instanceFollowRedirects = true
            connection.setRequestProperty("User-Agent", "narval-android")
            try {
                if (connection.responseCode !in 200..299) {
                    null
                } else {
                    // The resources bundle is legitimately a few megabytes;
                    // the cap exists so a broken or hostile response cannot
                    // exhaust memory, not to constrain the real download.
                    connection.inputStream.use { stream ->
                        val cap = 64 * 1024 * 1024
                        val out = java.io.ByteArrayOutputStream()
                        val buf = ByteArray(16384)
                        var total = 0
                        while (true) {
                            val n = stream.read(buf)
                            if (n < 0) break
                            total += n
                            if (total > cap) return@use null
                            out.write(buf, 0, n)
                        }
                        out.toByteArray()
                    }
                }
            } finally {
                connection.disconnect()
            }
        } catch (e: Exception) {
            null
        }
    }
}
