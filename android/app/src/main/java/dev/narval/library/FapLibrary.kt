package dev.narval.library

import android.content.Context
import java.io.File

/**
 * Installed-application library backed by app-private storage. Applications
 * are plain .fap files, so persistence is inherent; metadata comes from the
 * ELF .fapmeta section exactly as the core loader parses it.
 */
data class FapEntry(
    val file: File,
    val name: String,
    val apiMajor: Int,
    val apiMinor: Int,
    val version: UInt,
    val icon32: ByteArray?,
) {
    val displayName: String get() = name.ifBlank { file.nameWithoutExtension }
}

object FapMetaParser {
    private const val MAGIC = 0x52474448L
    private const val ICON_SIZE = 128 // 32x32 1bpp

    data class Meta(
        val name: String,
        val apiMajor: Int,
        val apiMinor: Int,
        val version: UInt,
        val icon32: ByteArray?,
    )

    fun parseMeta(bytes: ByteArray): Meta? {
        val metaSection = findSection(bytes, ".fapmeta") ?: return null
        if (metaSection.size < 56) return null
        fun le32(off: Int): Long =
            (metaSection[off].toLong() and 0xff) or
            ((metaSection[off + 1].toLong() and 0xff) shl 8) or
            ((metaSection[off + 2].toLong() and 0xff) shl 16) or
            ((metaSection[off + 3].toLong() and 0xff) shl 24)
        fun le16(off: Int): Int =
            (metaSection[off].toInt() and 0xff) or ((metaSection[off + 1].toInt() and 0xff) shl 8)
        if (le32(0) != MAGIC) return null
        val apiMinor = le16(8)
        val apiMajor = le16(10)
        val version = le32(16)
        var nameLen = 0
        while (nameLen < 32 && metaSection[20 + nameLen].toInt() != 0) nameLen++
        val name = String(metaSection, 20, nameLen, Charsets.UTF_8)
        val hasIcon = metaSection[52].toInt() != 0
        val icon = if (hasIcon && metaSection.size >= 53 + ICON_SIZE) {
            metaSection.copyOfRange(53, 53 + ICON_SIZE)
        } else null
        return Meta(name, apiMajor, apiMinor, version.toUInt(), icon)
    }

    /** Minimal ELF32 section lookup: enough for ET_REL fap containers.
     *  Every offset is treated as hostile input: fields are uint32 read into
     *  signed Int, so negative values and overflowing arithmetic are both
     *  reachable from a malformed file and must reject before indexing. */
    private fun findSection(bytes: ByteArray, wanted: String): ByteArray? {
        if (bytes.size < 52) return null
        fun le32at(off: Int): Long =
            (bytes[off].toLong() and 0xff) or
            ((bytes[off + 1].toLong() and 0xff) shl 8) or
            ((bytes[off + 2].toLong() and 0xff) shl 16) or
            ((bytes[off + 3].toLong() and 0xff) shl 24)
        fun le16at(off: Int): Int =
            (bytes[off].toInt() and 0xff) or ((bytes[off + 1].toInt() and 0xff) shl 8)
        if (bytes[0] != 0x7f.toByte() || bytes[1] != 'E'.code.toByte()) return null
        val shoff = le32at(0x20) // keep unsigned: section offsets are validated as Long
        val shentsize = le16at(0x2e)
        val shnum = le16at(0x30)
        val shstrndx = le16at(0x32)
        if (shnum <= 0 || shnum > 1024 || shstrndx >= shnum) return null
        if (shentsize < 40) return null
        fun sectionHeader(i: Int): LongArray? {
            val off = shoff + i.toLong() * shentsize
            if (off < 0 || off + 40 > bytes.size) return null
            return LongArray(10) { k -> le32at(off.toInt() + k * 4) }
        }
        val shstr = sectionHeader(shstrndx) ?: return null
        val strOff = shstr[4]
        val strSize = shstr[5]
        if (strOff < 0 || strOff >= bytes.size || strOff + strSize > bytes.size) return null
        for (i in 0 until shnum) {
            val sh = sectionHeader(i) ?: continue
            val nameOff = strOff + sh[0]
            if (nameOff < 0 || nameOff >= bytes.size) continue
            var end = nameOff.toInt()
            while (end < bytes.size && bytes[end].toInt() != 0) end++
            val sectionName = String(bytes, nameOff.toInt(), end - nameOff.toInt(), Charsets.UTF_8)
            if (sectionName == wanted) {
                val dataOff = sh[4]
                val size = sh[5]
                if (dataOff < 0 || size < 0 || dataOff + size > bytes.size) return null
                return bytes.copyOfRange(dataOff.toInt(), (dataOff + size).toInt())
            }
        }
        return null
    }
}

/** Normalizes an application name for identity matching: the catalog uses
 *  lowercase alias ids, manifests carry display names — case, spaces and
 *  punctuation must not defeat the comparison. */
fun normalizedFapName(raw: String): String = raw.lowercase().replace(Regex("[^a-z0-9]"), "")

class FapLibrary(private val context: Context) {
    private val dir: File
        get() = File(context.filesDir, "faps").apply { mkdirs() }

    fun list(): List<FapEntry> =
        dir.listFiles { f -> f.extension == "fap" }
            ?.sortedBy { it.name.lowercase() }
            ?.mapNotNull { file ->
                val bytes = try { file.readBytes() } catch (e: Exception) { return@mapNotNull null }
                // The parser must never take the whole listing down with one
                // malformed file — imports arrive over arbitrary-byte channels.
                val meta = runCatching { FapMetaParser.parseMeta(bytes) }.getOrNull()
                FapEntry(
                    file = file,
                    name = meta?.name ?: file.nameWithoutExtension,
                    apiMajor = meta?.apiMajor ?: 0,
                    apiMinor = meta?.apiMinor ?: 0,
                    version = meta?.version ?: 0u,
                    icon32 = meta?.icon32,
                )
            }
            ?: emptyList()

    /** Imports bytes under a collision-free display filename. Returns the entry.
     *  A caller-supplied identity (the catalog alias) wins over the manifest
     *  display name: the filename is the stable identity installedEntryOf
     *  matches on, while the meta name stays pure display metadata. Firmware
     *  system applications are the hard case — hid_usb and hid_ble both carry
     *  the meta name "Remote", so meta-first naming silently overwrote one
     *  with the other. */
    fun import(bytes: ByteArray, suggestedName: String? = null): FapEntry? {
        val meta = runCatching { FapMetaParser.parseMeta(bytes) }.getOrNull()
        val base = (suggestedName ?: meta?.name ?: "application")
            .replace(Regex("[^A-Za-z0-9_.-]"), "_")
        // Same display base, different content must not silently overwrite an
        // installed application — sanitize collisions apart, but keep the
        // exact-name idempotent reimport path stable for updates.
        var candidate = File(dir, "$base.fap")
        var suffix = 2
        while (candidate.exists() && !(runCatching { candidate.readBytes() }.getOrNull()?.contentEquals(bytes) == true)) {
            candidate = File(dir, "$base-$suffix.fap")
            suffix++
            if (suffix > 100) return null
        }
        return try {
            // Atomic materialization: a crash mid-write must not leave a
            // truncated .fap behind for the listing to choke on.
            val tmp = File(dir, "${candidate.name}.tmp")
            tmp.writeBytes(bytes)
            if (!tmp.renameTo(candidate)) {
                candidate.writeBytes(bytes)
                tmp.delete()
            }
            FapEntry(
                file = candidate,
                name = meta?.name ?: base,
                apiMajor = meta?.apiMajor ?: 0,
                apiMinor = meta?.apiMinor ?: 0,
                version = meta?.version ?: 0u,
                icon32 = meta?.icon32,
            )
        } catch (e: Exception) {
            null
        }
    }

    fun delete(entry: FapEntry) {
        entry.file.delete()
    }

    /** Removes every installed application; used by the data reset. */
    fun clear() {
        dir.listFiles()?.forEach { it.delete() }
    }

    fun readBytes(entry: FapEntry): ByteArray? =
        try { entry.file.readBytes() } catch (e: Exception) { null }
}
